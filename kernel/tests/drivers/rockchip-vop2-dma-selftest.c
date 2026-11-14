/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "vop2-dma-test"
#include"../../drivers/interaction/display/rockchip/vop2/rockchip-vop2.h"
#include<kernel/core/of.h>
#include<kernel/soc/iommu.h>
#include<kernel/tests/selftest.h>
#include<stdlib.h>

typedef struct vop2_dma_fixture{
	rockchip_vop2 vop;
	device consumer,*provider_dev;
	iommu_provider provider;
	iommu_domain domain;
	fdt tree;
	uint32_t dt[256],regs[0x2000/4];
	uint64_t pages[64];
	bool live[64];
	unsigned maps,unmaps;
	uint8_t*buffers;
}vop2_dma_fixture;

static unsigned passed,failed;
static void check(bool good,const char*message){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",message);}
}

static iommu_domain*domain_alloc(iommu_provider*provider,device*dev,const iommu_fwspec*spec,unsigned count){
	vop2_dma_fixture*f=provider->private;
	(void)spec;
	if(dev!=&f->consumer||count!=1)return NULL;
	f->domain.private=f;
	f->domain.aperture_end=UINT32_MAX;
	return &f->domain;
}
static void domain_free(iommu_domain*domain){(void)domain;}
static int domain_attach(iommu_domain*domain,device*dev,const iommu_fwspec*spec,unsigned count){
	(void)domain,(void)dev,(void)spec;
	return count==1?0:EINVAL;
}
static int domain_detach(iommu_domain*domain,device*dev){(void)domain,(void)dev;return 0;}
static int domain_map(iommu_domain*domain,uint64_t iova,uint64_t physical,size_t size,unsigned prot){
	vop2_dma_fixture*f=domain->private;
	(void)physical,(void)prot;
	for(size_t offset=0;offset<size;offset+=PAGE_SIZE){
		unsigned i;
		for(i=0;i<ARRAY_SIZE(f->live)&&f->live[i];i++);
		if(i==ARRAY_SIZE(f->live))return ENOSPC;
		f->pages[i]=iova+offset;f->live[i]=true;f->maps++;
	}
	return 0;
}
static size_t domain_unmap(iommu_domain*domain,uint64_t iova,size_t size){
	vop2_dma_fixture*f=domain->private;
	for(size_t offset=0;offset<size;offset+=PAGE_SIZE){
		unsigned i;
		for(i=0;i<ARRAY_SIZE(f->live);i++)if(f->live[i]&&f->pages[i]==iova+offset)break;
		if(i==ARRAY_SIZE(f->live))return offset;
		f->live[i]=false;f->unmaps++;
	}
	return size;
}
static uint64_t domain_translate(iommu_domain*domain,uint64_t iova){
	vop2_dma_fixture*f=domain->private;
	for(unsigned i=0;i<ARRAY_SIZE(f->live);i++)
		if(f->live[i]&&iova>=f->pages[i]&&iova-f->pages[i]<PAGE_SIZE)return iova;
	return UINT64_MAX;
}
static const iommu_ops domain_ops={
	.domain_alloc=domain_alloc,.domain_free=domain_free,.attach_dev=domain_attach,
	.detach_dev=domain_detach,.map=domain_map,.unmap=domain_unmap,.iova_to_phys=domain_translate,
};
static int provider_probe(device*dev){
	vop2_dma_fixture*f=*(vop2_dma_fixture**)dev->data;
	f->provider=(iommu_provider){.dev=dev,.ops=&domain_ops,.iommu_cells=1,.private=f};
	return iommu_provider_register(&f->provider);
}
static int provider_remove(device*dev){
	vop2_dma_fixture*f=*(vop2_dma_fixture**)dev->data;
	return iommu_provider_unregister(&f->provider);
}
static const driver provider_driver={
	.id="vop2-dma-provider",.name="VOP2 test IOMMU",.type=DRIVER_GENERIC,
	.data_size=sizeof(vop2_dma_fixture*),.probe=provider_probe,.remove=provider_remove,
};
static const rockchip_vop2_variant variant={.nr_vps=1};

static void frame(vop2_dma_fixture*f,bool latched){
	if(latched)vop2_write(&f->vop,VOP2_REG_CFG_DONE,0);
	vop2_write(&f->vop,VOP2_VP_INT_STATUS(0),VOP2_INT_FS_FIELD);
	(void)vop2_irq(0,&f->vop);
	/* RAM registers do not implement the device's W1C semantics. */
	vop2_write(&f->vop,VOP2_VP_INT_STATUS(0),0);
	(void)flush_work(&f->vop.planes[0].retire_work);
}

static int vop2_dma_selftest(void){
	vop2_dma_fixture*f=zalloc(sizeof(*f));
	display_timing mode={.hdisplay=32,.vdisplay=8};
	display_layer_view layers[4]={0};
	bool registered=false,attached=false;
	int node,r=ENOMEM;
	passed=failed=0;
	if(!f)return ENOMEM;
	/* The registered provider's device tombstone retains this fixture. */
	f->tree=f->dt;
	if(fdt_create_empty_tree(f->tree,sizeof(f->dt))){r=EIO;goto out;}
	node=fdt_add_subnode(f->tree,0,"iommu");
	fdt_setprop_u32(f->tree,node,"phandle",1);
	fdt_setprop_u32(f->tree,node,"#iommu-cells",1);
	node=fdt_add_subnode(f->tree,0,"display");
	fdt32_t spec[]={cpu_to_fdt32(1),0};
	fdt_setprop(f->tree,node,"iommus",spec,sizeof(spec));
	fdt_setprop(f->tree,node,"dma-coherent",NULL,0);
	f->consumer.of=(of_node){.fdt=&f->tree,.node=of_path_offset(f->tree,"/display")};
	f->provider_dev=device_create_by_driver(&provider_driver);
	if(!f->provider_dev)goto out;
	*(vop2_dma_fixture**)f->provider_dev->data=f;
	strlcpy(f->provider_dev->id,"vop2-dma-provider",sizeof(f->provider_dev->id));
	strlcpy(f->consumer.id,"vop2-dma-consumer",sizeof(f->consumer.id));
	f->provider_dev->of=(of_node){.fdt=&f->tree,.node=of_path_offset(f->tree,"/iommu")};
	if((r=device_register(drv_system,f->provider_dev)))goto out;
	registered=true;
	if((r=driver_call_probe(f->provider_dev))||(r=iommu_attach_device(&f->consumer)))goto out;
	attached=true;
	f->buffers=malloc((9*4+1)*PAGE_SIZE);
	if(!f->buffers){r=ENOMEM;goto out;}
	f->vop.dev=&f->consumer;f->vop.base=(uint8_t*)f->regs;f->vop.variant=&variant;
	spinlock_init(&f->vop.reg_lock);
	f->vop.vps[0].vop=&f->vop;f->vop.vps[0].crtc.private=&f->vop.vps[0];
	completion_init(&f->vop.vps[0].hold_done,"vop2-test-hold");
	rockchip_vop2_plane*p=&f->vop.planes[0];
	p->vop=&f->vop;p->window_base=0x1800;p->plane.private=p;
	vop2_plane_init_mappings(p);
	for(unsigned iteration=0;iteration<9;iteration++){
		unsigned count=iteration<5?1:4;
		for(unsigned i=0;i<count;i++)layers[i]=(display_layer_view){
			.buffer=(void*)(uintptr_t)(
				((uintptr_t)f->buffers+PAGE_SIZE-1)&
				~((uintptr_t)PAGE_SIZE-1))+(iteration*4+i)*PAGE_SIZE,
			.info={.format=FORMAT_BGRA8888,.width=8,.height=8,.stride=32,.buffer_size=256,
				.state={.x=i*8,.visible=true,.opaque=true,.opacity=255}},
		};
		unsigned unmaps=f->unmaps;
		r=vop2_plane_ops.commit(&p->plane,&f->vop.vps[0].crtc,&mode,layers,count);
		check(!r,"more than four successive commits, including four-layer frames, succeed");
		if(r)goto out;
		frame(f,false);
		check(f->unmaps==unmaps,"a pending CFG_DONE cannot retire the previous scanout");
		frame(f,true);
		check(f->unmaps==unmaps,"the first frame-start cannot retire a possibly in-flight frame");
		frame(f,true);
		check(f->maps-f->unmaps==count,"completed frames reclaim every old mapping and preserve all active layers");
	}
	unsigned unmaps=f->unmaps;
	vop2_plane_ops.disable(&p->plane,&f->vop.vps[0].crtc);
	frame(f,false);frame(f,true);
	check(f->unmaps==unmaps,"plane disable retains mappings until the disabling frame completes");
	frame(f,true);
	check(!dma_device_has_mappings(&f->consumer)&&f->maps==f->unmaps,"plane disable retires the last four-layer frame at runtime");
	r=vop2_plane_ops.commit(&p->plane,&f->vop.vps[0].crtc,&mode,layers,4);
	check(!r,"restart scanout before CRTC standby");
	if(r)goto out;
	unmaps=f->unmaps;
	f->vop.vps[0].clock_on=true;
	check(vop2_crtc_ops.atomic_disable_checked(&f->vop.vps[0].crtc)==ETIMEDOUT,
		"unconfirmed CRTC standby reports failure so the core retains frame ownership");
	check(f->unmaps==unmaps,"CRTC standby does not immediately unmap an in-flight frame");
	vop2_write(&f->vop,VOP2_VP_INT_STATUS(0),VOP2_INT_DSP_HOLD_VALID);
	(void)vop2_irq(0,&f->vop);
	vop2_write(&f->vop,VOP2_VP_INT_STATUS(0),0);
	(void)flush_work(&p->retire_work);
	check(f->vop.vps[0].stopped&&!dma_device_has_mappings(&f->consumer),
		"confirmed DSP_HOLD_VALID reclaims disabled scanout without further vblanks");
	f->vop.vps[0].clock_on=false;
	r=failed?EIO:0;
out:
	if(f->vop.planes[0].vop)vop2_plane_release_mappings(&f->vop.planes[0]);
	if(attached){int cleanup=iommu_detach_device(&f->consumer);if(!r)r=cleanup;}
	if(registered){int cleanup=device_unregister(f->provider_dev);if(!r)r=cleanup;}
	free(f->buffers);
	log_info("VOP2 DMA self test done: %u passed, %u failed",passed,failed);
	return r;
}

REGISTER_DRIVER_SELFTEST(vop2_dma,"vop2-dma","VOP2 frame mapping retirement",vop2_dma_selftest,SELFTEST_DEFAULT);
