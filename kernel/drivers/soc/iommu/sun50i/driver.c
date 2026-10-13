#define TAG "sun50i-iommu"
#include"sun50i-iommu.h"

static const iommu_ops sun50i_ops={
	.domain_alloc=sun50i_domain_alloc,
	.domain_free=sun50i_domain_free,
	.attach_dev=sun50i_attach,
	.detach_dev=sun50i_detach,
	.map=sun50i_map,
	.unmap=sun50i_unmap,
	.iova_to_phys=sun50i_iova_to_phys,
	.flush_all=sun50i_flush_all,
};

static unsigned sun50i_first_master(uint32_t value){
	unsigned master;
	for(master=0;master<SUN50I_MASTER_COUNT;master++)
		if(value&BIT(master))return master;
	return 0;
}

static bool sun50i_irq(unsigned irq,void*arg){
	sun50i_iommu_hw*hw=arg;
	uint32_t status,l1,l2,resets,data;
	uint64_t iova;
	unsigned master,aci;
	bool write=false;
	uintn_t flags;
	(void)irq;
	flags=spinlock_lock_irqsave(&hw->register_lock);
	status=sun50i_read(hw,SUN50I_INT_STATUS_REG);
	if(!(status&SUN50I_INT_MASK)){
		spinlock_unlock_irqrestore(&hw->register_lock,flags);
		return false;
	}
	l1=sun50i_read(hw,SUN50I_L1PG_INT_REG);
	l2=sun50i_read(hw,SUN50I_L2PG_INT_REG);
	if(status&SUN50I_INT_INVALID_L2){
		master=sun50i_first_master(l2);
		iova=sun50i_read(hw,SUN50I_INT_ERR_ADDR_L2_REG);
	}else if(status&SUN50I_INT_INVALID_L1){
		master=sun50i_first_master(l1);
		iova=sun50i_read(hw,SUN50I_INT_ERR_ADDR_L1_REG);
	}else{
		master=sun50i_first_master(status);
		iova=sun50i_read(hw,SUN50I_INT_ERR_ADDR_REG(master));
		data=sun50i_read(hw,SUN50I_INT_ERR_DATA_REG(master));
		aci=(data&SUN50I_PTE_ACI_MASK)>>SUN50I_PTE_ACI_SHIFT;
		write=aci==SUN50I_ACI_READ;
	}
	dev_err(
		hw->dev,"IOMMU master %u %s fault at 0x%08llx",master,
		write?"write":"read",(unsigned long long)iova
	);
	sun50i_write(hw,SUN50I_INT_CLEAR_REG,status);
	resets=(status|l1|l2)&SUN50I_INT_MASTER_MASK;
	sun50i_write(hw,SUN50I_RESET_REG,~resets);
	sun50i_write(hw,SUN50I_RESET_REG,SUN50I_RESET_RELEASE_ALL);
	spinlock_unlock_irqrestore(&hw->register_lock,flags);
	return true;
}

static void sun50i_release_irq(sun50i_iommu_hw*hw){
	if(!hw->irq_registered)return;
	irq_disable(hw->irq);
	(void)irq_unregister_handler(hw->irq,sun50i_irq,hw);
	hw->irq_registered=false;
}

static int sun50i_probe(device*dev){
	sun50i_iommu_hw*hw;
	device_mem*mem;
	irq_type type;
	int r;
	if(unlikely(!dev||!(hw=dev->data)||!(mem=dev->res)))return EINVAL;
	memzero(hw,sizeof(*hw));
	if(mem->length<SUN50I_L2PG_INT_REG+sizeof(uint32_t))return EINVAL;
	hw->dev=dev;
	hw->base=(uint8_t*)(uintptr_t)mem->base;
	hw->length=mem->length;
	mutex_init(&hw->lifecycle_lock,"sun50i-iommu");
	spinlock_init(&hw->register_lock);
	if(!(hw->clock=clk_get(dev,NULL)))return errno?:EPROBE_DEFER;
	if(!(hw->reset=reset_control_get(dev,NULL))){
		r=errno?:EPROBE_DEFER;
		goto fail_clk;
	}
	if((r=of_irq_get(&dev->of,0,&hw->irq,&type))!=0)goto fail_reset;
	if(
		(r=irq_register(hw->irq,sun50i_irq,hw,"sun50i-iommu"))!=0
	)
		goto fail_reset;
	hw->irq_registered=true;
	if((r=irq_set_type(hw->irq,type))!=0)goto fail_irq;
	irq_enable(hw->irq);
	hw->provider=(iommu_provider){
		.dev=dev,
		.ops=&sun50i_ops,
		.iommu_cells=1,
		.private=hw,
	};
	if((r=iommu_provider_register(&hw->provider))!=0)goto fail_irq;
	dev_info(dev,"Allwinner H6/H616 IOMMU registered");
	return 0;
	fail_irq:
	sun50i_release_irq(hw);
	fail_reset:
	reset_control_put(hw->reset);
	hw->reset=NULL;
	fail_clk:
	clk_put(hw->clock);
	hw->clock=NULL;
	return r;
}

static int sun50i_remove(device*dev){
	sun50i_iommu_hw*hw;
	int r;
	if(unlikely(!dev||!(hw=dev->data)))return EINVAL;
	if(
		hw->provider.registered&&
		(r=iommu_provider_unregister(&hw->provider))!=0
	)return r;
	if(hw->shared_domain)return EBUSY;
	sun50i_disable(hw);
	sun50i_release_irq(hw);
	reset_control_put(hw->reset);
	hw->reset=NULL;
	clk_put(hw->clock);
	hw->clock=NULL;
	hw->base=NULL;
	hw->length=0;
	return 0;
}

static of_match sun50i_of_match[]={
	{"allwinner,sun50i-h6-iommu",NULL},
	{"allwinner,sun50i-h616-iommu",NULL},
	{NULL,NULL},
};

static driver sun50i_driver={
	.id="sun50i-iommu",
	.name="Allwinner H6/H616 IOMMU",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(sun50i_iommu_hw),
	.of=sun50i_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
	.probe=sun50i_probe,
	.remove=sun50i_remove,
};

REGISTER_DRIVER(sun50i_driver);
