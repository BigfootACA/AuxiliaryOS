/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "adreno-import-test"
#include"../../drivers/gpu/adreno/gfx2d.h"
#include"../../drivers/gpu/adreno/platform.h"
#include<kernel/core/of.h>
#include"../../drivers/soc/iommu/iommu-core.h"
#include"../../drivers/soc/iommu/arm-smmu-pgtable.h"
#include<kernel/tests/selftest.h>
#include<kernel/task/task-api.h>
#include<kernel/task/wait-event.h>

typedef struct import_model{
	iommu_provider provider;
	iommu_domain domain;
	arm_lpae_pgtable table;
	device consumer,owner,*provider_dev;
	fdt tree;
	uint32_t storage[256];
	unsigned maps,flushes,fail_at,seed,unmaps,fail_unmaps,translations,releases;
}import_model;

static iommu_domain*domain_alloc(iommu_provider*provider,device*consumer,
	const iommu_fwspec*specs,unsigned int count){
	import_model*m=provider->private;
	(void)specs;(void)count;
	if(consumer!=&m->consumer)return NULL;
	m->domain.private=m,m->domain.aperture_end=UINT32_MAX;
	return &m->domain;
}
static void domain_free(iommu_domain*domain){(void)domain;}
static int attach(iommu_domain*domain,device*consumer,const iommu_fwspec*spec,unsigned count){
	import_model*m=domain->private;
	return consumer==&m->consumer&&count==1&&spec->args_count==1&&spec->args[0]==0?0:EINVAL;
}
static int detach(iommu_domain*domain,device*consumer){
	return consumer==&((import_model*)domain->private)->consumer?0:EINVAL;
}
static int map(iommu_domain*domain,uint64_t iova,uint64_t physical,size_t size,unsigned prot){
	import_model*m=domain->private;
	if(++m->maps==m->fail_at)return EIO;
	return arm_lpae_map(&m->table,iova,physical,size,prot);
}
static size_t unmap(iommu_domain*domain,uint64_t iova,size_t size){
	import_model*m=domain->private;
	m->unmaps++;
	if(m->fail_unmaps){m->fail_unmaps--;return 0;}
	return arm_lpae_unmap(&m->table,iova,size);
}
static uint64_t translate(iommu_domain*domain,uint64_t iova){
	import_model*m=domain->private;
	m->translations++;
	return arm_lpae_iova_to_phys(&m->table,iova);
}
static void flush(iommu_domain*domain){((import_model*)domain->private)->flushes++;}
static int handoff_release(iommu_domain*domain,device*consumer){
	import_model*m=domain->private;
	m->releases++;
	return consumer==&m->consumer?0:EINVAL;
}
static const iommu_ops import_ops={
	.domain_alloc=domain_alloc,.domain_free=domain_free,.attach_dev=attach,.detach_dev=detach,
	.map=map,.unmap=unmap,.iova_to_phys=translate,.flush_all=flush,.handoff_release=handoff_release,
};
static int probe(device*dev){
	import_model*m=*(import_model**)dev->data;
	m->provider=(iommu_provider){.dev=dev,.private=m,.ops=&import_ops,.iommu_cells=1};
	return iommu_provider_register(&m->provider);
}
static int remove_provider(device*dev){
	return iommu_provider_unregister(&(*(import_model**)dev->data)->provider);
}
static const driver import_driver={
	.id="adreno-import-iommu",.name="Adreno import test IOMMU",.type=DRIVER_GENERIC,
	.data_size=sizeof(import_model*),.probe=probe,.remove=remove_provider,
};
static int model_init(import_model*m){
	fdt32_t spec[]={cpu_to_fdt32(1),cpu_to_fdt32(0)};
	int node,error;
	m->tree=m->storage;
	if(fdt_create_empty_tree(m->tree,sizeof(m->storage))||
		(node=fdt_add_subnode(m->tree,0,"iommu"))<0||
		fdt_setprop_u32(m->tree,node,"phandle",1)||
		fdt_setprop_u32(m->tree,node,"#iommu-cells",1)||
		(node=fdt_add_subnode(m->tree,0,"consumer"))<0||
		fdt_setprop(m->tree,node,"iommus",spec,sizeof(spec)))return EINVAL;
	m->consumer.of=(of_node){.fdt=&m->tree,.node=node};
	if((error=arm_lpae_pgtable_init(&m->table,&m->owner,32,UINT64_C(0x0000ffffffffffff))))return error;
	if(!(m->provider_dev=device_create_by_driver(&import_driver)))return ENOMEM;
	*(import_model**)m->provider_dev->data=m;
	strlcpy(m->provider_dev->id,import_driver.id,sizeof(m->provider_dev->id));
	m->provider_dev->of=(of_node){.fdt=&m->tree,.node=of_path_offset(m->tree,"/iommu")};
	if((error=device_register(drv_system,m->provider_dev)))return error;
	if((error=driver_call_probe(m->provider_dev)))return error;
	return iommu_attach_device(&m->consumer);
}

static int mapping_stress(import_model*m){
	const uint64_t alias=0x70000000U;
	const unsigned prot=IOMMU_READ|IOMMU_WRITE|IOMMU_NOEXEC;
	dma_sg sg[64];
	for(unsigned seed=0;seed<256U;seed++){
		m->seed=seed;
		uint64_t base=0x3fff0000U+(seed%32U)*PAGE_SIZE;
		unsigned count=0,pages=0,occupied=seed%64U;
		size_t mapped=0,prefix=0;
		for(unsigned i=0;i<64U;){
			unsigned n=MIN(1U+(seed*17U+i*7U)%19U,64U-i);
			sg[count++]=(dma_sg){.addr=0x10000000U+i*2U*PAGE_SIZE,.len=n*PAGE_SIZE};
			i+=n;
		}
		if(arm_lpae_map(&m->table,base+occupied*PAGE_SIZE,alias,PAGE_SIZE,prot))return EIO;
		m->maps=m->flushes=0;
		if(iommu_map_sg_device(&m->consumer,base,sg,count,prot,&mapped,NULL)!=EEXIST)return EIO;
		for(unsigned i=0;i<count&&prefix+sg[i].len<=occupied*PAGE_SIZE;i++)prefix+=sg[i].len;
		if(mapped!=prefix||m->flushes!=(prefix?1U:0U))return EIO;
		if(mapped&&iommu_unmap_device(&m->consumer,base,mapped)!=mapped)return EIO;
		for(unsigned i=0;i<64U;i++)if(iommu_iova_to_phys_device(&m->consumer,base+i*PAGE_SIZE)!=
			(i==occupied?alias:UINT64_MAX))return EIO;
		uint64_t fresh=0;
		if(iommu_find_iova_device(&m->consumer,base,base+129U*PAGE_SIZE-1U,64U*PAGE_SIZE,&fresh)||
			fresh!=base+(occupied+1U)*PAGE_SIZE)return EIO;
		if(iommu_map_sg_device(&m->consumer,fresh,sg,count,prot,&mapped,NULL)||mapped!=64U*PAGE_SIZE)
			return EIO;
		for(unsigned i=0;i<count;i++)for(size_t off=0;off<sg[i].len;off+=PAGE_SIZE,pages++)
			if(iommu_iova_to_phys_device(&m->consumer,fresh+pages*PAGE_SIZE+123U)!=sg[i].addr+off+123U)
				return EIO;
		if(iommu_unmap_device(&m->consumer,fresh,mapped)!=mapped||
			iommu_iova_to_phys_device(&m->consumer,base+occupied*PAGE_SIZE)!=alias||
			iommu_unmap_device(&m->consumer,base+occupied*PAGE_SIZE,PAGE_SIZE)!=PAGE_SIZE)return EIO;
		/* A provider failure owns only the successful SG prefix. */
		m->maps=m->flushes=0,m->fail_at=1U+seed%count;
		prefix=0;
		for(unsigned i=0;i<m->fail_at-1U;i++)prefix+=sg[i].len;
		if(iommu_map_sg_device(&m->consumer,base,sg,count,prot,&mapped,NULL)!=EIO||mapped!=prefix||
			m->flushes!=(prefix?1U:0U))return EIO;
		m->fail_at=0;
		if(mapped&&iommu_unmap_device(&m->consumer,base,mapped)!=mapped)return EIO;
		for(unsigned i=0;i<130U;i++)if(iommu_iova_to_phys_device(&m->consumer,base+i*PAGE_SIZE)!=UINT64_MAX)
			return EIO;
	}
	return 0;
}

static bool covers(const cache_range*ranges,size_t count,const void*address){
	uintptr_t at=(uintptr_t)address;
	for(size_t i=0;i<count;i++)if(at>=(uintptr_t)ranges[i].addr&&at-(uintptr_t)ranges[i].addr<ranges[i].len)
		return true;
	return false;
}
static void cache_copy(const cache_range*ranges,size_t count,uint8_t*cpu,uint8_t*ram,size_t size,
	unsigned line,bool invalidate){
	for(size_t i=0;i<count;i++){
		size_t begin=(uint8_t*)ranges[i].addr-cpu,end=begin+ranges[i].len;
		begin=round_down(begin,line),end=MIN(round_up(end,line),size);
		if(invalidate)memcpy(cpu+begin,ram+begin,end-begin);
		else memcpy(ram+begin,cpu+begin,end-begin);
	}
}
static int cache_stress(void){
	const size_t size=336U*48U;
	uint8_t*cpu=memalign(PAGE_SIZE,size),*ram=malloc(size),*expected=malloc(size),*mask=malloc(40U*32U);
	int error=ENOMEM;
	if(!cpu||!ram||!expected||!mask)goto out;
	gfx_bo dst={.cpu=cpu,.size=size,.width=80,.height=48,.stride=336,
		.format=FORMAT_BGRA8888,.writable=true},source={.cpu=mask,.size=40U*32U,
		.width=33,.height=32,.stride=40,.format=FORMAT_A8};
	for(unsigned i=0;i<source.size;i++)mask[i]=(i*13U+i/40U*29U)&255U;
	for(unsigned seed=0;seed<256U;seed++){
		gfx2d_op ops[5];
		gfx2d_binding bindings[5];
		adreno_gfx_cache_plan plan;
		for(unsigned i=0;i<size;i++)cpu[i]=expected[i]=(i*37U+seed*19U)&255U,ram[i]=cpu[i]^0x5aU;
		for(unsigned i=0;i<ARRAY_SIZE(ops);i++){
			ops[i]=(gfx2d_op){.src=&source,.dst=&dst,.cmd={.op=GFX2D_MASK,
				.from={i,i,13+i,17+i},.to={(seed*7U+i*11U)%60U,(seed*3U+i*5U)%24U,13+i,17+i},
				.alpha=113+i*27,.argb=0xff804020,.flags=GFX2D_DST_STRAIGHT}};
			bindings[i]=(gfx2d_binding){.op=&ops[i]};
		}
		if((error=adreno_gfx_cache_plan_build(bindings,ARRAY_SIZE(bindings),&plan)))goto out;
		bool valid=true;
		for(unsigned i=0;i<ARRAY_SIZE(ops);i++){
			const struct gfx2d_rect*r=&ops[i].cmd.to,*s=&ops[i].cmd.from;
			for(unsigned y=0;y<r->h;y++)for(unsigned x=0;x<r->w*4U;x++){
				uint8_t*at=cpu+(r->y+y)*dst.stride+r->x*4U+x;
				if(!covers(plan.clean,plan.cleans,at)||!covers(plan.write,plan.writes,at))valid=false;
			}
			for(unsigned y=0;y<s->h;y++)for(unsigned x=0;x<s->w;x++){
				uint8_t*at=mask+(s->y+y)*source.stride+s->x+x;
				if(!covers(plan.clean,plan.cleans,at)||covers(plan.write,plan.writes,at))valid=false;
			}
		}
		/* Model dirty guard bytes sharing a line with device writes. */
		cache_range writes[10],cleans[10];
		size_t nw=0,nc=0;
		for(size_t i=0;i<plan.writes;i++)if((uintptr_t)plan.write[i].addr>=(uintptr_t)cpu&&
			(uintptr_t)plan.write[i].addr-(uintptr_t)cpu<size&&nw<ARRAY_SIZE(writes))writes[nw++]=plan.write[i];
		for(size_t i=0;i<plan.cleans;i++)if((uintptr_t)plan.clean[i].addr>=(uintptr_t)cpu&&
			(uintptr_t)plan.clean[i].addr-(uintptr_t)cpu<size&&nc<ARRAY_SIZE(cleans))cleans[nc++]=plan.clean[i];
		unsigned line=seed&1U?64U:128U;
		cache_copy(cleans,nc,cpu,ram,size,line,false);
		for(unsigned i=0;i<ARRAY_SIZE(ops);i++){
			gfx_bo reference=dst,device_view=dst;
			reference.cpu=expected,device_view.cpu=ram;
			gfx2d_op op=ops[i];
			op.dst=&reference;
			if((error=gfx2d_cpu_exec(&op)))break;
			op.dst=&device_view;
			if((error=gfx2d_cpu_exec(&op)))break;
		}
		cache_copy(writes,nw,cpu,ram,size,line,true);
		adreno_gfx_cache_plan_free(&plan);
		if(error||!valid||memcmp(cpu,expected,size)){
			log_error("cache ownership seed %u line %u failed",seed,line);
			error=EIO;goto out;
		}
	}
	gfx2d_op mixed={.src=&source,.dst=&dst,.cmd={.op=GFX2D_MASK,
		.from={0,0,8,8},.to={1,1,8,8},.alpha=255,.argb=0xff804020}};
	gfx2d_binding binding={.op=&mixed};
	adreno_gfx_cache_plan plan;
	dst.uncached=true;
	if((error=adreno_gfx_cache_plan_build(&binding,1,&plan)))goto out;
	bool valid=!plan.writes&&covers(plan.clean,plan.cleans,mask)&&!covers(plan.clean,plan.cleans,cpu);
	adreno_gfx_cache_plan_free(&plan);
	if(!valid){error=EIO;goto out;}
	source.uncached=true;
	if((error=adreno_gfx_cache_plan_build(&binding,1,&plan)))goto out;
	valid=!plan.reads&&!plan.writes&&!plan.cleans;
	adreno_gfx_cache_plan_free(&plan);
	if(!valid){error=EIO;goto out;}
	dst.uncached=false,dst.cpu_managed=true;
	if((error=adreno_gfx_cache_plan_build(&binding,1,&plan)))goto out;
	valid=!plan.writes&&plan.cleans==1&&covers(plan.clean,plan.cleans,cpu)&&
		covers(plan.clean,plan.cleans,cpu+size-1U);
	adreno_gfx_cache_plan_free(&plan);
	if(!valid){error=EIO;goto out;}
	dst.gpu_dirty=true;
	if((error=adreno_gfx_cache_plan_build(&binding,1,&plan)))goto out;
	valid=!plan.writes&&!plan.cleans;
	adreno_gfx_cache_plan_free(&plan);
	if(!valid){error=EIO;goto out;}
	dst.cpu_error=EIO;
	if(adreno_gfx_cache_plan_build(&binding,1,&plan)!=EIO||gfx_bo_cpu_acquire(&dst)!=EIO){
		error=EIO;goto out;
	}
	dst.cpu_error=0;
	if((error=gfx_bo_cpu_acquire(&dst))||dst.gpu_dirty){error=EIO;goto out;}
	if((error=adreno_gfx_cache_plan_build(&binding,1,&plan)))goto out;
	valid=plan.cleans==1&&!plan.writes;
	adreno_gfx_cache_plan_free(&plan);
	if(!valid){error=EIO;goto out;}
	mixed.cmd.to.x=dst.width;
	if(adreno_gfx_cache_plan_build(&binding,1,&plan)!=EINVAL){error=EIO;goto out;}
	error=0;
out:
	free(cpu),free(ram),free(expected),free(mask);
	return error;
}

static int retirement_stress(import_model*m){
	adreno_gfx_imports unsupported={.dev=&m->consumer};
	gfx_bo unbacked={0};
	adreno_gfx_mapping*unused=NULL;
	if(adreno_gfx_import_map(&unsupported,&unbacked,true,0x40000000U,0x40ffffffU,&unused)!=ENOTSUP||
		unused||unsupported.retired)return EIO;
	for(unsigned mode=0;mode<3;mode++){
		adreno_gfx_imports imports={.dev=&m->consumer};
		adreno_gfx_mapping*mapping=NULL;
		gfx_bo*bo=NULL;
		page*pages[2]={0};
		unsigned held=0;
		int error=gfx_bo_create(64,256,256,FORMAT_RGBA8888,&bo);
		if(error)return error;
		pages[0]=pages[1]=bo->pages[0];
		for(size_t i=1;i<bo->npages;i++){
			if(page_to_pfn(bo->pages[i])<page_to_pfn(pages[0]))pages[0]=bo->pages[i];
			if(page_to_pfn(bo->pages[i])>page_to_pfn(pages[1]))pages[1]=bo->pages[i];
		}
		for(unsigned i=0;i<2;i++){
			if(page_ref_inc(pages[i])<=0){error=EFAULT;goto out;}
			held++;
		}
		gfx_bo view={.pages=pages,.npages=2,.size=2*PAGE_SIZE,.backing_valid=true};
		m->fail_at=mode==2?m->maps+2:0;
		m->fail_unmaps=mode==2?1:0;
		error=adreno_gfx_import_map(&imports,&view,true,0x40000000U,0x40ffffffU,&mapping);
		if(mode==2){
			if(error!=EIO||mapping||!imports.retired||imports.retired->mapped!=PAGE_SIZE){error=EIO;goto out;}
		}else{
			if(error)goto out;
			adreno_gfx_import_use(mapping,11U);
			unsigned before=m->unmaps;
			if(mode==1)m->fail_unmaps=1;
			adreno_gfx_import_close(&imports,mapping);
			if(m->unmaps!=before){error=EIO;goto out;}
		}
		gfx_bo_put(bo);bo=NULL;
		for(unsigned i=0;i<2;i++)if(page_ref_read(pages[i])!=2){error=EIO;goto out;}
		if(mode==0){
			unsigned before=m->unmaps;
			if(adreno_gfx_import_reap(&imports,10U)!=EBUSY||m->unmaps!=before){error=EIO;goto out;}
			m->fail_unmaps=1;
		}
		if(adreno_gfx_import_reap(&imports,11U)!=EBUSY||!adreno_gfx_import_busy(&imports)){
			error=EIO;goto out;
		}
		error=adreno_gfx_import_reap(&imports,11U);
		if(error||imports.retired){error=EIO;goto out;}
		for(unsigned i=0;i<2;i++)if(page_ref_read(pages[i])!=1){error=EIO;goto out;}
		if(iommu_iova_to_phys_device(&m->consumer,0x40000000U)!=UINT64_MAX)error=EIO;
out:
		m->fail_at=m->fail_unmaps=0;
		(void)adreno_gfx_import_reap(&imports,UINT32_MAX);
		gfx_bo_put(bo);
		for(unsigned i=0;i<held;i++)if(page_ref_dec(pages[i])==0)free_page(pages[i]);
		if(error){log_error("import retirement mode %u failed",mode);return error;}
	}
	log_debug("Adreno imported DMA pins, failed-map rollback and failed-unmap retries passed");
	return 0;
}

typedef struct delayed_dma{
	completion entered,release;
	page*page;
}delayed_dma;

static int dma_complete(void*argument){
	delayed_dma*dma=argument;
	complete(&dma->entered);
	(void)wait_for_completion(&dma->release);
	memset(page_to_virt(dma->page),0x6d,PAGE_SIZE);
	return 0;
}

static int asynchronous_retirement(import_model*m){
	adreno_gfx_imports imports={.dev=&m->consumer};
	adreno_gfx_mapping*mapping=NULL;
	gfx_bo*bo=NULL;
	delayed_dma dma={0};
	task*executor=NULL;
	bool pinned=false;
	int error=gfx_bo_create(16,16,64,FORMAT_RGBA8888,&bo);
	completion_init(&dma.entered,"dma-entered");
	completion_init(&dma.release,"dma-release");
	if(error)goto out;
	dma.page=bo->pages[0];
	if(page_ref_inc(dma.page)<=0){error=EFAULT;goto out;}
	pinned=true;
	error=adreno_gfx_import_map(&imports,bo,true,0x40000000U,0x40ffffffU,&mapping);
	if(error)goto out;
	uint64_t iova=mapping->iova,physical=page_to_phys(dma.page);
	adreno_gfx_import_use(mapping,7U);
	adreno_gfx_import_use(mapping,11U);
	adreno_gfx_import_use(mapping,7U);
	executor=task_create_kernel_ex("adreno-delayed-dma",dma_complete,&dma,TASK_PRIORITY_DEFAULT,false);
	if(!executor){error=ENOMEM;goto close;}
	if(task_start(executor)){task_free(executor);executor=NULL;error=EIO;goto close;}
	error=selftest_wait_completion(&dma.entered);
close:
	adreno_gfx_import_close(&imports,mapping);mapping=NULL;
	gfx_bo_put(bo);bo=NULL;
	if(error)goto out;
	unsigned before=m->unmaps;
	if(adreno_gfx_import_reap(&imports,7U)!=EBUSY||m->unmaps!=before||
		page_ref_read(dma.page)!=2||iommu_iova_to_phys_device(&m->consumer,iova)!=physical){error=EIO;goto out;}
	/* The completion IRQ can precede the model's final DMA write. */
	if(adreno_gfx_import_reap(&imports,10U)!=EBUSY||m->unmaps!=before){error=EIO;goto out;}
	complete_all(&dma.release);
	(void)task_join(executor,NULL);executor=NULL;
	if(*(uint8_t*)page_to_virt(dma.page)!=0x6d||page_ref_read(dma.page)!=2){error=EIO;goto out;}
	if(adreno_gfx_import_reap(&imports,11U)||imports.retired||page_ref_read(dma.page)!=1||
		iommu_iova_to_phys_device(&m->consumer,iova)!=UINT64_MAX){error=EIO;goto out;}
	log_debug("Adreno asynchronous BO close retains last-fence IOVA and pages through delayed DMA");
out:
	complete_all(&dma.release);
	if(executor)(void)task_join(executor,NULL);
	if(mapping)adreno_gfx_import_close(&imports,mapping);
	(void)adreno_gfx_import_reap(&imports,UINT32_MAX);
	gfx_bo_put(bo);
	if(pinned&&page_ref_dec(dma.page)==0)free_page(dma.page);
	return error;
}

static int dma_storage_retirement(import_model*m){
	for(unsigned scattered=0;scattered<2;scattered++){
		device*owner=scattered?&m->consumer:&m->owner;
		adreno_gfx_imports imports={.dev=&m->consumer};
		adreno_gfx_mapping*mapping=NULL;
		gfx_bo*bo=NULL,*invalid=NULL;
		dma_addr_t address;
		size_t size=3*PAGE_SIZE;
		int error=dma_set_mask_and_coherent(owner,UINT32_MAX);
		void*cpu=error?NULL:scattered?dma_alloc_noncontiguous(owner,size,&address):
			dma_alloc_coherent(owner,size,&address);
		if(!cpu)return error?:ENOMEM;
		error=gfx_bo_import_dma(owner,cpu,address,size,16,48,256,FORMAT_RGBA8888,&bo);
		if(error)goto out;
		if(gfx_bo_import_dma(owner,(uint8_t*)cpu+1,address,size,16,48,256,FORMAT_RGBA8888,&invalid)!=ENOENT||
			gfx_bo_import_dma(owner,cpu,address+PAGE_SIZE,size,16,48,256,FORMAT_RGBA8888,&invalid)!=ENOENT||
			!gfx_bo_rect_valid(bo,&(struct gfx2d_rect){0,0,16,48})){error=EIO;goto out;}
		error=adreno_gfx_import_map(&imports,bo,true,0x40000000U,0x40ffffffU,&mapping);
		if(error)goto out;
		adreno_gfx_import_use(mapping,11);
		adreno_gfx_import_close(&imports,mapping);mapping=NULL;
		gfx_bo_put(bo);bo=NULL;
		if(dma_free_coherent_checked(owner,size,cpu,address)!=EBUSY||
			gfx_bo_import_dma(owner,cpu,address,size,16,48,256,FORMAT_RGBA8888,&invalid)!=EBUSY||
			adreno_gfx_import_reap(&imports,10)!=EBUSY){error=EIO;goto out;}
		memset(cpu,0x6d,size);
		m->fail_unmaps=1;
		if(adreno_gfx_import_reap(&imports,11)!=EBUSY||
			dma_free_coherent_checked(owner,size,cpu,address)!=EBUSY){error=EIO;goto out;}
		if(adreno_gfx_import_reap(&imports,11)){error=EIO;goto out;}
		if(*(uint8_t*)cpu!=0x6d)error=EIO;
out:
		m->fail_unmaps=0;
		if(mapping)adreno_gfx_import_close(&imports,mapping);
		(void)adreno_gfx_import_reap(&imports,UINT32_MAX);
		gfx_bo_put(invalid);
		gfx_bo_put(bo);
		int cleanup=dma_free_coherent_checked(owner,size,cpu,address);
		if(error||cleanup)return error?:cleanup;
	}
	log_debug("Adreno DMA storage retains allocation and alias through fences and failed unmaps");
	return 0;
}

typedef struct batch_race{
	adreno_gfx_imports imports;
	adreno_gfx_mapping*mapping;
	mutex lock;
	completion entered,signal,start;
	gfx2d_queue*queue;
	gfx2d_op op;
	uint64_t point;
	uint32_t fence,retired;
	unsigned maps,closes;
	bool delay;
}batch_race;

static int race_map(gfx2d_engine*engine,gfx_bo*bo,bool write,void**out){
	batch_race*race=engine->private_data;
	adreno_gfx_mapping*mapping=NULL;
	mutex_lock_uninterruptible(&race->lock);
	int error=adreno_gfx_import_map(&race->imports,bo,write,0x40000000U,0x40ffffffU,&mapping);
	if(!error)race->mapping=mapping,race->maps++;
	mutex_unlock(&race->lock);
	*out=mapping;
	return error;
}

static void race_unmap(gfx2d_engine*engine,gfx_bo*bo,bool write,void*private){
	batch_race*race=engine->private_data;
	(void)bo,(void)write;
	mutex_lock_uninterruptible(&race->lock);
	race->closes++;
	adreno_gfx_import_close(&race->imports,private);
	(void)adreno_gfx_import_reap(&race->imports,race->retired);
	race->mapping=NULL;
	mutex_unlock(&race->lock);
}

static int race_batch(gfx2d_engine*engine,const gfx2d_binding*ops,size_t count){
	batch_race*race=engine->private_data;
	if(count!=1)return EINVAL;
	mutex_lock_uninterruptible(&race->lock);
	adreno_gfx_import_use(ops[0].dst,++race->fence);
	mutex_unlock(&race->lock);
	if(race->delay){
		complete(&race->entered);
		(void)wait_for_completion(&race->signal);
	}
	*(uint8_t*)ops[0].op->dst->cpu=0x6d;
	mutex_lock_uninterruptible(&race->lock);
	race->retired=race->fence;
	mutex_unlock(&race->lock);
	return 0;
}

static const gfx2d_ops race_ops={
	.persistent_maps=true,.map=race_map,.unmap=race_unmap,.batch=race_batch,
};

static int race_submit(void*argument){
	batch_race*race=argument;
	(void)wait_for_completion(&race->start);
	int error=gfx2d_submit(race->queue,&race->op,1,NULL,0,&race->point);
	gfx_bo_put(race->op.dst);
	return error;
}

static int race_close(void*argument){
	batch_race*race=argument;
	(void)wait_for_completion(&race->start);
	gfx_bo_put(race->op.dst);
	return 0;
}

static int batch_close_race(import_model*m){
	for(unsigned iteration=0;iteration<33;iteration++){
		bool concurrent=iteration!=0;
		batch_race race={.imports={.dev=&m->consumer}};
		gfx2d_engine engine={.name="adreno-batch-race",.ops=&race_ops,
			.caps=GFX2D_CAP(GFX2D_FILL),.formats=GFX2D_FORMAT(FORMAT_RGBA8888),.private_data=&race};
		gfx_bo*bo=NULL;
		page*pinned=NULL;
		task*submitter=NULL,*closer=NULL;
		int result=0,error=gfx_bo_create(16,16,64,FORMAT_RGBA8888,&bo);
		mutex_init(&race.lock,"batch-race");
		completion_init(&race.entered,"batch-entered");
		completion_init(&race.signal,"batch-signal");
		completion_init(&race.start,"batch-start");
		if(!error&&!(race.queue=gfx2d_queue_create()))error=ENOMEM;
		if(!error)error=gfx2d_engine_register(&engine);
		if(error)goto out;
		race.op=(gfx2d_op){.dst=bo,.cmd={.op=GFX2D_FILL,.to={0,0,16,16}}};
		pinned=bo->pages[0];
		if(page_ref_inc(pinned)<=0){pinned=NULL;error=EFAULT;goto out;}
		error=gfx2d_submit(race.queue,&race.op,1,NULL,0,&race.point);
		if(!error)error=gfx2d_wait(race.queue,race.point,2000);
		if(error)goto out;
		uint64_t iova=race.mapping->iova,physical=page_to_phys(pinned);
		unsigned unmaps=m->unmaps;
		race.delay=true;
		if(concurrent){
			submitter=task_create_kernel_ex("batch-submit",race_submit,&race,TASK_PRIORITY_DEFAULT,false);
			closer=task_create_kernel_ex("batch-close",race_close,&race,TASK_PRIORITY_DEFAULT,false);
			if(!submitter||!closer){
				if(submitter)task_free(submitter);
				if(closer)task_free(closer);
				submitter=closer=NULL;error=ENOMEM;goto out;
			}
			/* Each racing caller owns a reference until submit has copied it. */
			gfx_bo_get(bo);
			if(task_start(submitter)){task_free(submitter);task_free(closer);submitter=closer=NULL;
				gfx_bo_put(bo);error=EIO;goto out;}
			if(task_start(closer)){task_free(closer);closer=NULL;complete_all(&race.start);
				error=EIO;goto out;}
			bo=NULL;
			complete_all(&race.start);
			(void)task_join(submitter,&result);submitter=NULL;
			(void)task_join(closer,NULL);closer=NULL;
			if(result){error=result;goto out;}
		}else{
			error=gfx2d_submit(race.queue,&race.op,1,NULL,0,&race.point);
			if(error)goto out;
		}
		error=selftest_wait_completion(&race.entered);
		if(error)goto out;
		gfx_bo_put(bo);bo=NULL;
		if(race.maps!=1||race.closes||!engine.mappings||race.mapping->fence!=2||
			page_ref_read(pinned)!=4||m->unmaps!=unmaps||
			iommu_iova_to_phys_device(&m->consumer,iova)!=physical){error=EIO;goto out;}
		complete_all(&race.signal);
		error=gfx2d_wait(race.queue,race.point,2000);
		if(!error&&(race.closes!=1||engine.mappings||race.imports.retired||m->unmaps!=unmaps+1||
			page_ref_read(pinned)!=1||*(uint8_t*)page_to_virt(pinned)!=0x6d||
			iommu_iova_to_phys_device(&m->consumer,iova)!=UINT64_MAX))error=EIO;
out:
		complete_all(&race.start);
		complete_all(&race.signal);
		if(submitter)(void)task_join(submitter,NULL);
		if(closer)(void)task_join(closer,NULL);
		gfx2d_queue_destroy(race.queue);
		gfx_bo_put(bo);
		gfx2d_engine_unregister(&engine);
		(void)adreno_gfx_import_reap(&race.imports,UINT32_MAX);
		if(pinned&&page_ref_dec(pinned)==0)free_page(pinned);
		if(error)return error;
	}
	log_debug("Adreno batch submit versus BO close: queued-only and 32 concurrent closes retain fence mapping once");
	return 0;
}

static int import_hint_stress(import_model*m){
	const uint64_t base=0x40000000U,last=base+32U*PAGE_SIZE-1U;
	adreno_gfx_imports imports={.dev=&m->consumer,.profile=true};
	adreno_gfx_mapping*maps[32]={0},*extra=NULL;
	gfx_bo*bo=NULL;
	unsigned before=m->translations;
	int error=gfx_bo_create_cached(8,8,32,FORMAT_RGBA8888,&bo);
	if(error)return error;
	for(unsigned i=0;i<ARRAY_SIZE(maps);i++){
		error=adreno_gfx_import_map(&imports,bo,true,base,last,&maps[i]);
		if(error||maps[i]->base!=base+i*PAGE_SIZE){error=EIO;goto out;}
	}
	if(m->translations-before!=32U||imports.timing.calls!=32U||
		imports.timing.failures||imports.timing.pages!=32U){error=EIO;goto out;}
	if(adreno_gfx_import_map(&imports,bo,true,base,last,&extra)!=ENOSPC||extra){error=EIO;goto out;}
	adreno_gfx_import_use(maps[0],7U);
	adreno_gfx_import_close(&imports,maps[0]);maps[0]=NULL;
	if(adreno_gfx_import_reap(&imports,6U)!=EBUSY||
		adreno_gfx_import_map(&imports,bo,true,base,last,&extra)!=ENOSPC){error=EIO;goto out;}
	if(adreno_gfx_import_reap(&imports,7U)){error=EIO;goto out;}
	/* A stale hint must wrap and validate every candidate before reuse. */
	imports.next_iova=base+PAGE_SIZE;
	error=adreno_gfx_import_map(&imports,bo,true,base,last,&maps[0]);
	if(error||maps[0]->base!=base||!imports.timing.wraps){error=EIO;goto out;}
	adreno_gfx_import_close(&imports,maps[0]);maps[0]=NULL;
	if(adreno_gfx_import_reap(&imports,7U)){error=EIO;goto out;}
	imports.next_iova=UINT64_MAX;
	m->fail_at=m->maps+1U;
	if(adreno_gfx_import_map(&imports,bo,true,base,last,&extra)!=EIO||extra){error=EIO;goto out;}
	m->fail_at=0;
	if(adreno_gfx_import_reap(&imports,UINT32_MAX)){error=EIO;goto out;}
	error=adreno_gfx_import_map(&imports,bo,true,base,last,&maps[0]);
	if(error||maps[0]->base!=base||imports.timing.failures!=3U)error=EIO;
out:
	m->fail_at=0;
	if(extra)adreno_gfx_import_close(&imports,extra);
	for(unsigned i=0;i<ARRAY_SIZE(maps);i++)if(maps[i])adreno_gfx_import_close(&imports,maps[i]);
	if(adreno_gfx_import_reap(&imports,UINT32_MAX)&&!error)error=EIO;
	gfx_bo_put(bo);
	if(!error)log_debug("Adreno next-fit imports: 32 probes, wrap, exhaustion and fence-retained holes passed");
	return error;
}

/* Mapping and closing over and over stays in the window, which the rest of the range backs when it is full. */
static int import_window_stress(import_model*m){
	const uint64_t base=0x40000000U,window=16U*PAGE_SIZE,last=base+64U*PAGE_SIZE-1U;
	adreno_gfx_imports imports={.dev=&m->consumer,.window=window};
	adreno_gfx_mapping*maps[17]={0};
	gfx_bo*bo=NULL;
	int error=gfx_bo_create_cached(8,8,32,FORMAT_RGBA8888,&bo);
	if(error)return error;
	for(unsigned i=0;i<48U;i++){
		if((error=adreno_gfx_import_map(&imports,bo,true,base,last,&maps[0])))goto out;
		if(maps[0]->base<base||maps[0]->base>=base+window){
			log_error("Adreno import %u at %#"FMT_H64" left the window",i,maps[0]->base);
			error=EIO;goto out;
		}
		adreno_gfx_import_close(&imports,maps[0]);maps[0]=NULL;
		if((error=adreno_gfx_import_reap(&imports,UINT32_MAX)))goto out;
	}
	/* Sixteen held fill it: the next one goes past, onto none of them. */
	for(unsigned i=0;i<ARRAY_SIZE(maps);i++){
		if((error=adreno_gfx_import_map(&imports,bo,true,base,last,&maps[i])))goto out;
		bool inside=maps[i]->base<base+window;
		for(unsigned j=0;j<i;j++)if(maps[j]->base==maps[i]->base)error=EIO;
		if(inside!=(i<16U))error=EIO;
		if(error)goto out;
	}
out:
	for(unsigned i=0;i<ARRAY_SIZE(maps);i++)if(maps[i])adreno_gfx_import_close(&imports,maps[i]);
	if(adreno_gfx_import_reap(&imports,UINT32_MAX)&&!error)error=EIO;
	gfx_bo_put(bo);
	if(error)log_error("Adreno IOVA window: %s",strerror(error));
	return error;
}

static int native_handoff(import_model*m){
	adreno_gmu_host gmu={.dev=&m->consumer};
	adreno_platform*gpu=zalloc(sizeof(*gpu));
	int error;
	if(!gpu)return ENOMEM;
	gpu->dev=&m->consumer,gpu->gmu=&gmu;
	m->releases=0;
	__atomic_store_n(&m->consumer.dma_stopped,true,__ATOMIC_RELEASE);
	error=adreno_native_release(gpu);
	__atomic_store_n(&m->consumer.dma_stopped,false,__ATOMIC_RELEASE);
	free(gpu);
	if(!error&&(m->releases||!iommu_device_is_attached(&m->consumer)))error=EIO;
	if(error)log_error("Adreno handoff released %u SMMU streams as untranslated contexts: %s",
		m->releases,strerror(error));
	else log_info("Adreno handoff leaves its stopped SMMU streams to the IOMMU stop");
	return error;
}

static int adreno_import_selftest(void){
	/* Driver tombstones retain the tree and callback context. */
	import_model*m=zalloc(sizeof(*m));
	int error,cleanup;
	if(!m)return ENOMEM;
	error=model_init(m);
	if(!error){
		error=mapping_stress(m);
		if(error)log_error("fragmented import seed %u maps %u flushes %u failed",m->seed,m->maps,m->flushes);
		if(!error)error=retirement_stress(m);
		if(!error)error=asynchronous_retirement(m);
		if(!error)error=dma_storage_retirement(m);
		if(!error)error=batch_close_race(m);
		if(!error)error=import_hint_stress(m);
		if(!error)error=import_window_stress(m);
		if(!error)error=native_handoff(m);
		cleanup=iommu_detach_device(&m->consumer);
		if(!error)error=cleanup;
	}
	if(m->provider.registered){
		cleanup=device_unregister(m->provider_dev);
		if(!error)error=cleanup;
	}
	if(m->table.root)arm_lpae_pgtable_destroy(&m->table);
	if(!error)error=cache_stress();
	if(!error)log_info("adreno import self test: 512 stress iterations passed, 0 failed");
	return error;
}
REGISTER_DRIVER_SELFTEST(adreno_import,"adreno-import","Adreno import ownership stress",
	adreno_import_selftest,SELFTEST_DEFAULT);
