#include"rockchip-iommu.h"

static void rk_flush_all(iommu_domain*core){
	rk_iommu_domain*domain=core?core->private:NULL;
	rk_iommu_hw*hw;
	unsigned i;
	int r;
	if(!domain||(hw=domain->hw)==NULL)return;
	if(unlikely((r=rk_iommu_lock(hw))!=0))return;
	if(domain->attach_refs){
		for(i=0;i<hw->base_count;i++)
			rk_iommu_write(hw,i,RK_MMU_COMMAND,RK_MMU_CMD_ZAP);
	}
	mutex_unlock(&hw->lock);
}

static const iommu_ops rk_iommu_ops={
	.domain_alloc=rk_domain_alloc,
	.domain_free=rk_domain_free,
	.attach_dev=rk_attach,
	.detach_dev=rk_detach,
	.map=rk_map,
	.unmap=rk_unmap,
	.iova_to_phys=rk_iova_to_phys,
	.flush_all=rk_flush_all,
};

static bool rk_fault_irq(unsigned irq,void*arg){
	rk_iommu_hw*hw=arg;
	bool handled=false;
	unsigned i;
	(void)irq;
	for(i=0;i<hw->base_count;i++){
		uint32_t status=rk_iommu_read(hw,i,RK_MMU_INT_STATUS);
		uint32_t iova;
		if(!status)continue;
		handled=true;
		iova=rk_iommu_read(hw,i,RK_MMU_PAGE_FAULT_ADDR);
		if(status&RK_MMU_IRQ_PAGE_FAULT){
			uint32_t mmu_status=rk_iommu_read(hw,i,RK_MMU_STATUS);
			dev_err(
				hw->dev,"IOMMU %s fault at 0x%08x",
				mmu_status&RK_MMU_STATUS_WRITE?"write":"read",iova
			);
			rk_iommu_write(hw,i,RK_MMU_COMMAND,RK_MMU_CMD_ZAP);
			rk_iommu_write(hw,i,RK_MMU_COMMAND,RK_MMU_CMD_FAULT_DONE);
		}
		if(status&RK_MMU_IRQ_BUS_ERROR)
			dev_err(hw->dev,"IOMMU bus error at 0x%08x",iova);
		rk_iommu_write(hw,i,RK_MMU_INT_CLEAR,status);
	}
	return handled;
}

static void rk_release_clocks(rk_iommu_hw*hw){
	unsigned i;
	for(i=ARRAY_SIZE(hw->clocks);i;i--){
		if(hw->clocks[i-1]){
			clk_disable_unprepare(hw->clocks[i-1]);
			clk_put(hw->clocks[i-1]);
			hw->clocks[i-1]=NULL;
		}
	}
}

static int rk_prepare_clocks(rk_iommu_hw*hw){
	static const char*const names[]={
		"aclk",
		"iface",
	};
	unsigned i;
	int r;
	for(i=0;i<ARRAY_SIZE(names);i++){
		hw->clocks[i]=clk_get_optional(hw->dev,names[i]);
		if(!hw->clocks[i]){
			if(errno){
				r=errno;
				goto fail;
			}
			continue;
		}
		if((r=clk_prepare_enable(hw->clocks[i]))!=0)goto fail;
	}
	return 0;
	fail:
	rk_release_clocks(hw);
	return r;
}

static void rk_release_irqs(rk_iommu_hw*hw){
	while(hw->irq_count){
		unsigned irq=hw->irqs[--hw->irq_count];
		irq_disable(irq);
		(void)irq_unregister_handler(irq,rk_fault_irq,hw);
	}
}

static int rk_iommu_probe(device*dev){
	rk_iommu_hw*hw;
	device_mem*mem;
	irq_type type;
	unsigned i,count;
	int r;
	if(
		unlikely(
			!dev||!(hw=dev->data)||!dev->of.match||
			!(hw->variant=dev->of.match->data)||!dev->res
		)
	)return EINVAL;
	memzero(hw,sizeof(*hw));
	hw->variant=dev->of.match->data;
	hw->dev=dev;
	mutex_init(&hw->lock,"rockchip-iommu");
	count=0;
	for(mem=dev->res;mem;mem=mem->next)count++;
	if(unlikely(!count||(size_t)count>SIZE_MAX/sizeof(*hw->bases)))return EOVERFLOW;
	if(unlikely(!(hw->bases=zalloc((size_t)count*sizeof(*hw->bases)))))return ENOMEM;
	for(mem=dev->res;mem;mem=mem->next){
		if(mem->length<RK_MMU_INT_STATUS+sizeof(uint32_t)){
			r=EINVAL;
			goto fail;
		}
		hw->bases[hw->base_count++]=(uint8_t*)(uintptr_t)mem->base;
	}
	hw->reset_disabled=of_count_u8(&dev->of,"rockchip,disable-mmu-reset")>=0;
	if((r=rk_prepare_clocks(hw))!=0)goto fail;
	for(i=0;i<RK_MAX_IRQS;i++){
		r=of_irq_get(&dev->of,(int)i,&hw->irqs[i],&type);
		if(r){
			if(i&&r==ENOENT)break;
			goto fail_clocks;
		}
		if(
			(r=irq_register(hw->irqs[i],rk_fault_irq,hw,"rockchip-iommu"))!=0
		)
			goto fail_irqs;
		hw->irq_count++;
		if((r=irq_set_type(hw->irqs[i],type))!=0)goto fail_irqs;
		irq_enable(hw->irqs[i]);
	}
	hw->provider=(iommu_provider){
		.dev=dev,
		.ops=&rk_iommu_ops,
		.iommu_cells=0,
		.private=hw,
	};
	if((r=iommu_provider_register(&hw->provider))!=0)goto fail_irqs;
	dev_info(
		dev,"Rockchip %s IOMMU with %u MMU block%s",
		hw->variant->v2?"v2":"v1",hw->base_count,
		hw->base_count==1?"":"s"
	);
	return 0;
	fail_irqs:
	rk_release_irqs(hw);
	fail_clocks:
	rk_release_clocks(hw);
	fail:
	free(hw->bases);
	hw->bases=NULL;
	hw->base_count=0;
	return r;
}

static int rk_iommu_remove(device*dev){
	rk_iommu_hw*hw;
	int r;
	if(unlikely(!dev||!(hw=dev->data)))return EINVAL;
	if(
		hw->provider.registered&&
		(r=iommu_provider_unregister(&hw->provider))!=0
	)return r;
	if(hw->shared_domain)return EBUSY;
	if(hw->bases&&(r=rk_disable(hw))!=0)return r;
	rk_release_irqs(hw);
	rk_release_clocks(hw);
	free(hw->bases);
	hw->bases=NULL;
	hw->base_count=0;
	return 0;
}

static of_match rk_iommu_of_match[]={
	{"rockchip,iommu",&rk_iommu_v1},
	{"rockchip,rk3568-iommu",&rk_iommu_v2},
	{"rockchip,rk3576-iommu",&rk_iommu_v2},
	{"rockchip,rk3588-iommu",&rk_iommu_v2},
	{NULL,NULL},
};

static driver rk_iommu_driver={
	.id="rockchip-iommu",
	.name="Rockchip IOMMU",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(rk_iommu_hw),
	.of=rk_iommu_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
	.probe=rk_iommu_probe,
	.remove=rk_iommu_remove,
};

REGISTER_DRIVER(rk_iommu_driver);
