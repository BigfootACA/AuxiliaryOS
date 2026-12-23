/* SPDX-License-Identifier: GPL-2.0 */
/* Rockchip DesignWare PCIe INTx and MSI interrupt domains. */

#include "rockchip-dw-pcie.h"
#include<kernel/core/of.h>

static void rk_pcie_intx_enable(irq_data*data){
	rockchip_dw_pcie*pcie=data?data->chip_data:NULL;
	if(!pcie||data->hwirq>=4)return;
	rk_pcie_apb_write(pcie,PCIE_CLIENT_INTR_MASK_LEGACY,(uint32_t)BIT(data->hwirq)<<16);
}

static void rk_pcie_intx_disable(irq_data*data){
	rockchip_dw_pcie*pcie=data?data->chip_data:NULL;
	uint32_t bit;
	if(!pcie||data->hwirq>=4)return;
	bit=(uint32_t)BIT(data->hwirq);
	rk_pcie_apb_write(pcie,PCIE_CLIENT_INTR_MASK_LEGACY,bit|(bit<<16));
}

static int rk_pcie_intx_set_type(irq_data*data,irq_type type){
	(void)data;
	return type==IRQ_TYPE_LEVEL_HIGH||type==IRQ_TYPE_NONE?0:ENOTSUP;
}

static int rk_pcie_intx_translate(irq_domain*domain,const irq_fwspec*spec,uint64_t*hwirq,irq_type*type){
	(void)domain;
	if(!spec||!hwirq||!type||spec->param_count!=1||spec->param[0]>=4)return EINVAL;
	*hwirq=spec->param[0];
	*type=IRQ_TYPE_LEVEL_HIGH;
	return 0;
}

static int rk_pcie_intx_map(irq_domain*domain,irq_data*data){
	rockchip_dw_pcie*pcie=domain?domain->host_data:NULL;
	if(!pcie||!data||data->hwirq>=4)return ERANGE;
	data->chip=&pcie->intx_chip;
	data->chip_data=pcie;
	return 0;
}

static const irq_domain_ops rk_pcie_intx_domain_ops={
	.translate=rk_pcie_intx_translate,
	.map=rk_pcie_intx_map,
};

static bool rk_pcie_intx_cascade(unsigned irq,void*arg){
	rockchip_dw_pcie*pcie=arg;
	uint32_t pending;
	(void)irq;
	if(!pcie||!pcie->intx_domain)return false;
	pending=mmio_read32(pcie->apb+PCIE_CLIENT_INTR_STATUS_LEGACY)&0xfU;
	while(pending){
		unsigned bit=(unsigned)__builtin_ctz(pending);
		pending&=pending-1;
		(void)irq_dispatch_domain(pcie->intx_domain,bit,bit);
	}
	return true;
}

int rk_pcie_setup_intx(rockchip_dw_pcie*pcie){
	fdt tree=of_node_get_fdt(&pcie->dev->of);
	of_node child_of={0};
	irq_data*parent_data;
	irq_type parent_type=IRQ_TYPE_NONE;
	irq_domain*parent=NULL;
	int child;
	int r;
	child=of_subnode_offset(tree,pcie->dev->of.node,"legacy-interrupt-controller");
	if(child<0)return ENODEV;
	child_of.fdt=pcie->dev->of.fdt;
	child_of.node=child;
	if((r=of_irq_get(&child_of,0,&pcie->intx_parent_irq,&parent_type))!=0)return r;
	parent_data=irq_get_data(pcie->intx_parent_irq);
	if(parent_data)parent=parent_data->domain;
	if(!parent)return EPROBE_DEFER;
	pcie->intx_chip=(irq_chip){
		.name="rockchip-pcie-intx",
		.data=pcie,
		.enable=rk_pcie_intx_enable,
		.disable=rk_pcie_intx_disable,
		.set_type=rk_pcie_intx_set_type,
	};
	pcie->intx_domain=irq_domain_create(
		"rockchip-pcie-intx",tree,child,4,&pcie->intx_chip,
		&rk_pcie_intx_domain_ops,pcie,parent,0
	);
	if(!pcie->intx_domain)return errno?:ENOMEM;
	rk_pcie_apb_write(pcie,PCIE_CLIENT_INTR_MASK_LEGACY,0x000f000fU);
	for(unsigned i=0;i<4;i++){
		unsigned mapped;
		if((r=irq_domain_create_mapping(pcie->intx_domain,i,IRQ_TYPE_LEVEL_HIGH,&mapped))!=0)return r;
	}
	if((r=irq_register(pcie->intx_parent_irq,rk_pcie_intx_cascade,pcie,"rockchip-pcie-intx"))!=0)return r;
	pcie->intx_parent_registered=true;
	if(parent_type!=IRQ_TYPE_NONE&&(r=irq_set_type(pcie->intx_parent_irq,parent_type))!=0)return r;
	irq_enable(pcie->intx_parent_irq);
	return 0;
}

static void rk_pcie_msi_enable(irq_data*data){
	rockchip_dw_pcie*pcie=data?data->chip_data:NULL;
	uintn_t flags;
	if(!pcie||data->hwirq>=RK_PCIE_MSI_VECTORS)return;
	flags=spinlock_lock_irqsave(&pcie->irq_lock);
	pcie->msi_mask&=~(uint32_t)BIT(data->hwirq);
	rk_pcie_dbi_write32(pcie,PCIE_MSI_INTR0_MASK,pcie->msi_mask);
	spinlock_unlock_irqrestore(&pcie->irq_lock,flags);
}

static void rk_pcie_msi_disable(irq_data*data){
	rockchip_dw_pcie*pcie=data?data->chip_data:NULL;
	uintn_t flags;
	if(!pcie||data->hwirq>=RK_PCIE_MSI_VECTORS)return;
	flags=spinlock_lock_irqsave(&pcie->irq_lock);
	pcie->msi_mask|=(uint32_t)BIT(data->hwirq);
	rk_pcie_dbi_write32(pcie,PCIE_MSI_INTR0_MASK,pcie->msi_mask);
	spinlock_unlock_irqrestore(&pcie->irq_lock,flags);
}

static void rk_pcie_msi_eoi(irq_data*data,uint64_t token){
	rockchip_dw_pcie*pcie=data?data->chip_data:NULL;
	(void)token;
	if(pcie&&data->hwirq<RK_PCIE_MSI_VECTORS)rk_pcie_dbi_write32(pcie,PCIE_MSI_INTR0_STATUS,(uint32_t)BIT(data->hwirq));
}

static int rk_pcie_msi_map(irq_domain*domain,irq_data*data){
	rockchip_dw_pcie*pcie=domain?domain->host_data:NULL;
	if(!pcie||!data||data->hwirq>=RK_PCIE_MSI_VECTORS)return ERANGE;
	data->chip=&pcie->msi_chip;
	data->chip_data=pcie;
	data->flags|=IRQ_DATA_MSI;
	data->type=IRQ_TYPE_EDGE_RISING;
	return 0;
}

static const irq_domain_ops rk_pcie_msi_domain_ops={.map=rk_pcie_msi_map};

static int rk_pcie_msi_alloc(void*data,uint32_t devid,unsigned*irq,uint64_t*address,uint32_t*message){
	rockchip_dw_pcie*pcie=data;
	unsigned bit;
	uintn_t flags;
	int r;
	(void)devid;
	if(!pcie||!irq||!address||!message)return EINVAL;
	flags=spinlock_lock_irqsave(&pcie->msi_lock);
	for(bit=0;bit<RK_PCIE_MSI_VECTORS;bit++)if(!(pcie->msi_used&BIT(bit)))break;
	if(bit==RK_PCIE_MSI_VECTORS){
		spinlock_unlock_irqrestore(&pcie->msi_lock,flags);
		return ENOSPC;
	}
	pcie->msi_used|=(uint32_t)BIT(bit);
	spinlock_unlock_irqrestore(&pcie->msi_lock,flags);
	if((r=irq_domain_create_mapping(pcie->msi_domain,bit,IRQ_TYPE_EDGE_RISING,irq))!=0){
		flags=spinlock_lock_irqsave(&pcie->msi_lock);
		pcie->msi_used&=~(uint32_t)BIT(bit);
		spinlock_unlock_irqrestore(&pcie->msi_lock,flags);
		return r;
	}
	*address=(uint32_t)pcie->cfg_res->real;
	*message=bit;
	return 0;
}

static int rk_pcie_msi_alloc_event(void*data,uint32_t devid,uint32_t event,unsigned*irq,uint64_t*address,uint32_t*message){
	(void)event;
	return rk_pcie_msi_alloc(data,devid,irq,address,message);
}

static void rk_pcie_msi_free(void*data,unsigned irq){
	rockchip_dw_pcie*pcie=data;
	irq_data*irqd=irq_get_data(irq);
	uintn_t flags;
	unsigned bit;
	if(!pcie||!irqd||irqd->domain!=pcie->msi_domain||irqd->hwirq>=RK_PCIE_MSI_VECTORS)return;
	bit=(unsigned)irqd->hwirq;
	if(irq_domain_dispose_mapping(irq)!=0)return;
	flags=spinlock_lock_irqsave(&pcie->msi_lock);
	pcie->msi_used&=~(uint32_t)BIT(bit);
	spinlock_unlock_irqrestore(&pcie->msi_lock,flags);
}

static const struct pci_msi_ops rk_pcie_msi_ops={
	.alloc=rk_pcie_msi_alloc,
	.alloc_event=rk_pcie_msi_alloc_event,
	.free=rk_pcie_msi_free,
};

static bool rk_pcie_msi_cascade(unsigned irq,void*arg){
	rockchip_dw_pcie*pcie=arg;
	uint32_t pending;
	uintn_t flags;
	(void)irq;
	if(!pcie||!pcie->msi_domain)return false;
	flags=spinlock_lock_irqsave(&pcie->irq_lock);
	pending=rk_pcie_dbi_read32(pcie,PCIE_MSI_INTR0_STATUS)&~pcie->msi_mask;
	spinlock_unlock_irqrestore(&pcie->irq_lock,flags);
	while(pending){
		unsigned bit=(unsigned)__builtin_ctz(pending);
		pending&=pending-1;
		(void)irq_dispatch_domain(pcie->msi_domain,bit,bit);
	}
	return true;
}

static int rk_pcie_irq_by_name(rockchip_dw_pcie*pcie,const char*name,unsigned*irq,irq_type*type){
	fdt tree=of_node_get_fdt(&pcie->dev->of);
	int index;
	if(!tree)return ENODEV;
	index=fdt_stringlist_search(tree,pcie->dev->of.node,"interrupt-names",name);
	if(index<0)return ENOENT;
	return of_irq_get(&pcie->dev->of,index,irq,type);
}

int rk_pcie_setup_msi(rockchip_dw_pcie*pcie){
	fdt tree=of_node_get_fdt(&pcie->dev->of);
	irq_data*parent_data;
	irq_domain*parent=NULL;
	irq_type parent_type=IRQ_TYPE_NONE;
	uint64_t target=(uint32_t)pcie->cfg_res->real;
	int r;
	if((r=rk_pcie_irq_by_name(pcie,"msi",&pcie->msi_parent_irq,&parent_type))!=0)return r;
	parent_data=irq_get_data(pcie->msi_parent_irq);
	if(parent_data)parent=parent_data->domain;
	if(!parent)return EPROBE_DEFER;
	pcie->msi_chip=(irq_chip){
		.name="rockchip-pcie-msi",
		.data=pcie,
		.eoi=rk_pcie_msi_eoi,
		.enable=rk_pcie_msi_enable,
		.disable=rk_pcie_msi_disable,
	};
	pcie->msi_domain=irq_domain_create(
		"rockchip-pcie-msi",tree,pcie->dev->of.node,RK_PCIE_MSI_VECTORS,
		&pcie->msi_chip,&rk_pcie_msi_domain_ops,pcie,parent,IRQ_DOMAIN_MSI
	);
	if(!pcie->msi_domain)return errno?:ENOMEM;
	r=pci_msi_controller_register(
		tree,pcie->dev->of.node,
		&rk_pcie_msi_ops,pcie
	);
	if(r)return r;
	pcie->msi_controller_registered=true;
	pcie->msi_mask=UINT32_MAX;
	rk_pcie_dbi_write32(pcie,PCIE_MSI_INTR0_MASK,pcie->msi_mask);
	rk_pcie_dbi_write32(pcie,PCIE_MSI_INTR0_STATUS,UINT32_MAX);
	rk_pcie_dbi_write32(pcie,PCIE_MSI_INTR0_ENABLE,UINT32_MAX);
	rk_pcie_dbi_write32(pcie,PCIE_MSI_ADDR_LO,(uint32_t)target);
	rk_pcie_dbi_write32(pcie,PCIE_MSI_ADDR_HI,0);
	if((r=irq_register(pcie->msi_parent_irq,rk_pcie_msi_cascade,pcie,"rockchip-pcie-msi"))!=0)return r;
	pcie->msi_parent_registered=true;
	if(parent_type!=IRQ_TYPE_NONE&&(r=irq_set_type(pcie->msi_parent_irq,parent_type))!=0)return r;
	irq_enable(pcie->msi_parent_irq);
	return 0;
}

int rk_pcie_cleanup_irqs(rockchip_dw_pcie*pcie){
	fdt tree=pcie->dev?of_node_get_fdt(&pcie->dev->of):NULL;
	int r;
	int ret=0;
	if(pcie->msi_controller_registered){
		r=pci_msi_controller_unregister(tree,pcie->dev->of.node);
		if(r&&!ret)ret=r;
		pcie->msi_controller_registered=false;
	}
	if(pcie->msi_domain){
		rk_pcie_dbi_write32(pcie,PCIE_MSI_INTR0_MASK,UINT32_MAX);
		rk_pcie_dbi_write32(pcie,PCIE_MSI_INTR0_ENABLE,0);
		rk_pcie_dbi_write32(pcie,PCIE_MSI_INTR0_STATUS,UINT32_MAX);
	}
	if(pcie->msi_parent_registered){
		r=irq_unregister_handler(pcie->msi_parent_irq,rk_pcie_msi_cascade,pcie);
		if(r&&!ret)ret=r;
		pcie->msi_parent_registered=false;
	}
	if(pcie->msi_domain){
		(void)irq_domain_dispose_mappings(pcie->msi_domain);
		r=irq_domain_remove(pcie->msi_domain);
		if(r&&!ret)ret=r;
		pcie->msi_domain=NULL;
	}
	if(pcie->intx_parent_registered){
		r=irq_unregister_handler(pcie->intx_parent_irq,rk_pcie_intx_cascade,pcie);
		if(r&&!ret)ret=r;
		pcie->intx_parent_registered=false;
	}
	if(pcie->intx_domain){
		(void)irq_domain_dispose_mappings(pcie->intx_domain);
		r=irq_domain_remove(pcie->intx_domain);
		if(r&&!ret)ret=r;
		pcie->intx_domain=NULL;
	}
	return ret;
}
