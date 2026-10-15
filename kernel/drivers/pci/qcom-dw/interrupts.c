/* SPDX-License-Identifier: GPL-2.0 */
/* Qualcomm DesignWare PCIe internal MSI controller. */

#include "qcom-dw-pcie.h"

static void qcom_pcie_msi_enable(irq_data*data){
	qcom_pcie*pcie=data?data->chip_data:NULL;
	unsigned bank;
	unsigned bit;
	uintn_t flags;
	if(!pcie||data->hwirq>=pcie->msi_vector_count)return;
	bank=(unsigned)data->hwirq/QCOM_PCIE_MSI_PER_BANK;
	bit=(unsigned)data->hwirq%QCOM_PCIE_MSI_PER_BANK;
	flags=spinlock_lock_irqsave(&pcie->irq_lock);
	pcie->msi_mask[bank]&=~(uint32_t)BIT(bit);
	qcom_pcie_dbi_write32(pcie,PCIE_MSI_INTR_MASK(bank),pcie->msi_mask[bank]);
	spinlock_unlock_irqrestore(&pcie->irq_lock,flags);
}

static void qcom_pcie_msi_disable(irq_data*data){
	qcom_pcie*pcie=data?data->chip_data:NULL;
	unsigned bank;
	unsigned bit;
	uintn_t flags;
	if(!pcie||data->hwirq>=pcie->msi_vector_count)return;
	bank=(unsigned)data->hwirq/QCOM_PCIE_MSI_PER_BANK;
	bit=(unsigned)data->hwirq%QCOM_PCIE_MSI_PER_BANK;
	flags=spinlock_lock_irqsave(&pcie->irq_lock);
	pcie->msi_mask[bank]|=(uint32_t)BIT(bit);
	qcom_pcie_dbi_write32(pcie,PCIE_MSI_INTR_MASK(bank),pcie->msi_mask[bank]);
	spinlock_unlock_irqrestore(&pcie->irq_lock,flags);
}


static int qcom_pcie_msi_map(irq_domain*domain,irq_data*data){
	qcom_pcie*pcie=domain?domain->host_data:NULL;
	if(!pcie||!data||data->hwirq>=pcie->msi_vector_count)return ERANGE;
	data->chip=&pcie->msi_chip;
	data->chip_data=pcie;
	data->flags|=IRQ_DATA_MSI;
	data->type=IRQ_TYPE_EDGE_RISING;
	return 0;
}

static const irq_domain_ops qcom_pcie_msi_domain_ops={
	.map=qcom_pcie_msi_map,
};

static int qcom_pcie_msi_alloc_aligned(
	void *data, uint32_t devid, unsigned int alignment, unsigned int *irq,
	uint64_t *address, uint32_t *message
)
{
	qcom_pcie*pcie=data;
	unsigned vector;
	uintn_t flags;
	int r;
	(void)devid;
	if (!pcie || !irq || !address || !message || !alignment ||
	    alignment > UINT16_MAX + 1U || (alignment & (alignment - 1U)))
		return EINVAL;
	flags=spinlock_lock_irqsave(&pcie->msi_lock);
	for (vector = 0; vector < pcie->msi_vector_count; vector += alignment) {
		unsigned bank=vector/QCOM_PCIE_MSI_PER_BANK;
		unsigned bit=vector%QCOM_PCIE_MSI_PER_BANK;
		if(!(pcie->msi_used[bank]&BIT(bit)))break;
	}
	if (vector >= pcie->msi_vector_count) {
		spinlock_unlock_irqrestore(&pcie->msi_lock,flags);
		return ENOSPC;
	}
	pcie->msi_used[vector/QCOM_PCIE_MSI_PER_BANK]|=(uint32_t)BIT(vector%QCOM_PCIE_MSI_PER_BANK);
	spinlock_unlock_irqrestore(&pcie->msi_lock,flags);
	if(pcie->msi_gicm){
		*irq=pcie->gicm_irqs[vector];
		*address=pcie->msi_gicm_address;
		*message=pcie->msi_gicm_base+vector;
		return 0;
	}
	if((r=irq_domain_create_mapping(pcie->msi_domain,vector,IRQ_TYPE_EDGE_RISING,irq))!=0){
		flags=spinlock_lock_irqsave(&pcie->msi_lock);
		pcie->msi_used[vector/QCOM_PCIE_MSI_PER_BANK]&=~(uint32_t)BIT(vector%QCOM_PCIE_MSI_PER_BANK);
		spinlock_unlock_irqrestore(&pcie->msi_lock,flags);
		return r;
	}
	*address=pcie->msi_doorbell_dma;
	*message=vector;
	return 0;
}

static int qcom_pcie_msi_alloc(
	void *data, uint32_t devid, unsigned int *irq, uint64_t *address, uint32_t *message
)
{
	return qcom_pcie_msi_alloc_aligned(data, devid, 1, irq, address, message);
}

static int qcom_pcie_msi_alloc_event(
	void*data,uint32_t devid,uint32_t event,unsigned*irq,uint64_t*address,uint32_t*message
){
	(void)event;
	return qcom_pcie_msi_alloc(data,devid,irq,address,message);
}

static void qcom_pcie_msi_free(void*data,unsigned irq){
	qcom_pcie*pcie=data;
	irq_data*irqd=irq_get_data(irq);
	uintn_t flags;
	unsigned vector;
	unsigned bank;
	unsigned bit;
	if(pcie&&pcie->msi_gicm){
		for(vector=0;vector<pcie->msi_vector_count;vector++)
			if(pcie->gicm_irqs[vector]==irq)break;
		if(vector==pcie->msi_vector_count)return;
		flags=spinlock_lock_irqsave(&pcie->msi_lock);
		pcie->msi_used[vector/QCOM_PCIE_MSI_PER_BANK]&=~(uint32_t)BIT(vector%QCOM_PCIE_MSI_PER_BANK);
		spinlock_unlock_irqrestore(&pcie->msi_lock,flags);
		return;
	}
	if(!pcie||!irqd||irqd->domain!=pcie->msi_domain||irqd->hwirq>=pcie->msi_vector_count)return;
	vector=(unsigned)irqd->hwirq;
	bank=vector/QCOM_PCIE_MSI_PER_BANK;
	bit=vector%QCOM_PCIE_MSI_PER_BANK;
	if(irq_domain_dispose_mapping(irq)!=0)return;
	flags=spinlock_lock_irqsave(&pcie->msi_lock);
	pcie->msi_used[bank]&=~(uint32_t)BIT(bit);
	spinlock_unlock_irqrestore(&pcie->msi_lock,flags);
}

struct qcom_msi_release {
	qcom_pcie *pcie;
	unsigned int bank, bit;
};

static int qcom_pcie_msi_quiesce(void *context)
{
	struct qcom_msi_release *release = context;
	qcom_pcie *pcie = release->pcie;
	uint32_t mask, check;
	uintn_t flags;

	flags = spinlock_lock_irqsave(&pcie->irq_lock);
	mask = pcie->msi_mask[release->bank] | (uint32_t)BIT(release->bit);
	qcom_pcie_dbi_write32(pcie, PCIE_MSI_INTR_MASK(release->bank), mask);
	check = qcom_pcie_dbi_read32(pcie, PCIE_MSI_INTR_MASK(release->bank));
	if (check & BIT(release->bit))
		pcie->msi_mask[release->bank] = mask;
	spinlock_unlock_irqrestore(&pcie->irq_lock, flags);
	return check & BIT(release->bit) ? 0 : EIO;
}

static int qcom_pcie_msi_free_checked(void *data, unsigned int irq)
{
	qcom_pcie *pcie = data;
	irq_data *irqd = irq_get_data(irq);
	struct qcom_msi_release release;
	uintn_t flags;
	int r;

	if (!pcie || pcie->msi_gicm)
		return ENOTSUP;
	if (!irqd || irqd->domain != pcie->msi_domain ||
	    irqd->hwirq >= pcie->msi_vector_count)
		return EINVAL;
	release = (struct qcom_msi_release) {
		.pcie = pcie,
		.bank = (unsigned int)irqd->hwirq / QCOM_PCIE_MSI_PER_BANK,
		.bit = (unsigned int)irqd->hwirq % QCOM_PCIE_MSI_PER_BANK,
	};
	flags = spinlock_lock_irqsave(&pcie->msi_lock);
	r = pcie->msi_used[release.bank] & BIT(release.bit) ? 0 : ENOENT;
	spinlock_unlock_irqrestore(&pcie->msi_lock, flags);
	if (r)
		return r;
	r = irq_domain_dispose_mapping_checked(irq, qcom_pcie_msi_quiesce, &release);
	if (r)
		return r;
	flags = spinlock_lock_irqsave(&pcie->msi_lock);
	pcie->msi_used[release.bank] &= ~(uint32_t)BIT(release.bit);
	spinlock_unlock_irqrestore(&pcie->msi_lock, flags);
	return 0;
}

static int qcom_pcie_msi_alloc_checked(void *data, uint32_t devid,
				     unsigned int *irq, uint64_t *address,
				     uint32_t *message, bool *retained)
{
	qcom_pcie *pcie = data;
	int r;

	if (!retained)
		return EINVAL;
	*retained = false;
	if (!pcie || pcie->msi_gicm)
		return ENOTSUP;
	r = qcom_pcie_msi_alloc(data, devid, irq, address, message);
	if (!r)
		*retained = true;
	return r;
}

static int qcom_pcie_msi_alloc_aligned_checked(
	void *data, uint32_t devid, unsigned int alignment, unsigned int *irq,
	uint64_t *address, uint32_t *message, bool *retained
)
{
	qcom_pcie *pcie = data;
	int r;

	if (!retained)
		return EINVAL;
	*retained = false;
	if (!pcie || pcie->msi_gicm)
		return ENOTSUP;
	r = qcom_pcie_msi_alloc_aligned(data, devid, alignment, irq, address, message);
	if (!r)
		*retained = true;
	return r;
}

static const struct pci_msi_ops qcom_pcie_msi_ops={
	.alloc=qcom_pcie_msi_alloc,
	.alloc_event=qcom_pcie_msi_alloc_event,
	.free=qcom_pcie_msi_free,
	.alloc_checked = qcom_pcie_msi_alloc_checked,
	.alloc_aligned_checked = qcom_pcie_msi_alloc_aligned_checked,
	.free_checked = qcom_pcie_msi_free_checked,
};

static bool qcom_pcie_msi_cascade(unsigned irq,void*arg){
	qcom_pcie_msi_parent*parent=arg;
	qcom_pcie*pcie=parent?parent->pcie:NULL;
	uint32_t pending;
	uintn_t flags;
	(void)irq;
	if(!pcie||!pcie->msi_domain||parent->bank>=pcie->msi_bank_count)return false;
	flags=spinlock_lock_irqsave(&pcie->irq_lock);
	pending=qcom_pcie_dbi_read32(pcie,PCIE_MSI_INTR_STATUS(parent->bank))&~pcie->msi_mask[parent->bank];
	spinlock_unlock_irqrestore(&pcie->irq_lock,flags);
	while(pending){
		unsigned bit=(unsigned)__builtin_ctz(pending);
		pending&=pending-1U;
		qcom_pcie_dbi_write32(pcie, PCIE_MSI_INTR_STATUS(parent->bank), (uint32_t)BIT(bit));
		(void)irq_dispatch_domain(pcie->msi_domain,parent->bank*QCOM_PCIE_MSI_PER_BANK+bit,bit);
	}
	return true;
}

static int qcom_pcie_irq_from_map(qcom_pcie*pcie,uint32_t interrupt,unsigned*irq,irq_type*type){
	fdt tree=of_node_get_fdt(&pcie->dev->of);
	const fdt32_t*map;
	const fdt32_t*mask;
	const fdt32_t*property;
	uint32_t child[8]={0};
	unsigned child_address_cells;
	unsigned child_irq_cells;
	unsigned child_cells;
	unsigned map_words;
	unsigned position=0;
	int length;
	property=fdt_getprop(tree,pcie->dev->of.node,"#address-cells",&length);
	if(!property||length!=4)return EINVAL;
	child_address_cells=fdt32_to_cpu(*property);
	property=fdt_getprop(tree,pcie->dev->of.node,"#interrupt-cells",&length);
	if(!property||length!=4)return EINVAL;
	child_irq_cells=fdt32_to_cpu(*property);
	child_cells=child_address_cells+child_irq_cells;
	if(child_irq_cells!=1U||child_cells>ARRAY_SIZE(child))return ENOTSUP;
	child[child_address_cells]=interrupt;
	mask=fdt_getprop(tree,pcie->dev->of.node,"interrupt-map-mask",&length);
	if(mask&&length!=(int)(child_cells*sizeof(*mask)))return EINVAL;
	if(!mask&&length!=-FDT_ERR_NOTFOUND)return EINVAL;
	map=fdt_getprop(tree,pcie->dev->of.node,"interrupt-map",&length);
	if(!map||length<=0||length%(int)sizeof(*map))return EINVAL;
	map_words=(unsigned)length/sizeof(*map);
	while(position<map_words){
		irq_fwspec spec={.fdt=tree};
		unsigned parent_address_cells=0;
		unsigned parent_irq_cells;
		int parent_node;
		uint32_t phandle;
		bool match=true;
		if(map_words-position<child_cells+1U)return EINVAL;
		for(unsigned i=0;i<child_cells;i++){
			uint32_t entry=fdt32_to_cpu(map[position+i]);
			uint32_t bits=mask?fdt32_to_cpu(mask[i]):UINT32_MAX;
			if((entry&bits)!=(child[i]&bits))match=false;
		}
		phandle=fdt32_to_cpu(map[position+child_cells]);
		if(!phandle||of_find_node_offset_by_phandle(tree,phandle,&parent_node)!=0)return EINVAL;
		property=fdt_getprop(tree,parent_node,"#address-cells",&length);
		if(property){
			if(length!=4)return EINVAL;
			parent_address_cells=fdt32_to_cpu(*property);
		}else if(length!=-FDT_ERR_NOTFOUND)return EINVAL;
		property=fdt_getprop(tree,parent_node,"#interrupt-cells",&length);
		if(!property||length!=4)return EINVAL;
		parent_irq_cells=fdt32_to_cpu(*property);
		if(!parent_irq_cells||parent_irq_cells>IRQ_FWSPEC_CELLS)return ENOTSUP;
		position+=child_cells+1U;
		if(map_words-position<parent_address_cells+parent_irq_cells)return EINVAL;
		if(match){
			spec.node=parent_node;
			spec.param_count=parent_irq_cells;
			for(unsigned i=0;i<parent_irq_cells;i++)
				spec.param[i]=fdt32_to_cpu(map[position+parent_address_cells+i]);
			return irq_domain_resolve(&spec,irq,type);
		}
		position+=parent_address_cells+parent_irq_cells;
	}
	return ENOENT;
}

static int qcom_pcie_irq_by_name(qcom_pcie*pcie,const char*name,unsigned*irq,irq_type*type){
	fdt tree=of_node_get_fdt(&pcie->dev->of);
	int index;
	if(!tree)return ENOENT;
	index=fdt_stringlist_search(tree,pcie->dev->of.node,"interrupt-names",name);
	if(index<0)return ENOENT;
	if(pcie->cfg->downstream_binding){
		uint32_t interrupt;
		if(of_read_u32_index(&pcie->dev->of,"interrupts",index,&interrupt)!=0)return EINVAL;
		return qcom_pcie_irq_from_map(pcie,interrupt,irq,type);
	}
	return of_irq_get(&pcie->dev->of,index,irq,type);
}

int qcom_pcie_cleanup_msi(qcom_pcie*pcie){
	fdt tree=pcie->dev?of_node_get_fdt(&pcie->dev->of):NULL;
	int r;
	if(pcie->msi_controller_registered){
		if((r=pci_msi_controller_unregister(tree,pcie->dev->of.node))!=0)return r;
		pcie->msi_controller_registered=false;
	}
	if(pcie->msi_gicm){
		memzero(pcie->gicm_irqs,sizeof(pcie->gicm_irqs));
		memzero(pcie->gicm_types,sizeof(pcie->gicm_types));
		memzero(pcie->msi_used,sizeof(pcie->msi_used));
		pcie->msi_gicm=false;
		pcie->msi_gicm_address=0;
		pcie->msi_gicm_base=0;
		pcie->msi_vector_count=0;
		return 0;
	}
	for(unsigned bank=0;bank<pcie->msi_bank_count;bank++){
		if(pcie->dbi){
			qcom_pcie_dbi_write32(pcie,PCIE_MSI_INTR_MASK(bank),UINT32_MAX);
			qcom_pcie_dbi_write32(pcie,PCIE_MSI_INTR_ENABLE(bank),0);
			qcom_pcie_dbi_write32(pcie,PCIE_MSI_INTR_STATUS(bank),UINT32_MAX);
		}
		if(pcie->msi_parent[bank].registered){
			r = irq_unregister_handler(pcie->msi_parent[bank].irq,
					   qcom_pcie_msi_cascade, &pcie->msi_parent[bank]);
			if (r && r != ENOENT)
				return r;
			pcie->msi_parent[bank].registered=false;
		}
	}
	if(pcie->msi_domain){
		r = irq_domain_dispose_mappings(pcie->msi_domain);
		if (r)
			return r;
		r = irq_domain_remove(pcie->msi_domain);
		if (r)
			return r;
		pcie->msi_domain=NULL;
	}
	if(pcie->msi_doorbell){
		dma_free_coherent(pcie->dev,PAGE_SIZE,pcie->msi_doorbell,pcie->msi_doorbell_dma);
		pcie->msi_doorbell=NULL;
		pcie->msi_doorbell_dma=0;
	}
	pcie->msi_bank_count=0;
	pcie->msi_vector_count=0;
	return 0;
}

static int qcom_pcie_setup_gicm_msi(qcom_pcie*pcie){
	fdt tree=of_node_get_fdt(&pcie->dev->of);
	const fdt32_t*property;
	char name[8];
	int length;
	int r;
	property=fdt_getprop(tree,pcie->dev->of.node,"qcom,msi-gicm-addr",&length);
	if(!property||length!=4)return EINVAL;
	pcie->msi_gicm_address=fdt32_to_cpu(*property);
	property=fdt_getprop(tree,pcie->dev->of.node,"qcom,msi-gicm-base",&length);
	if(!property||length!=4)return EINVAL;
	pcie->msi_gicm_base=fdt32_to_cpu(*property);
	pcie->msi_gicm=true;
	pcie->msi_vector_count=QCOM_PCIE_MAX_GICM_MSI;
	for(unsigned vector=0;vector<pcie->msi_vector_count;vector++){
		snprintf(name,sizeof(name),"msi_%u",vector);
		if((r=qcom_pcie_irq_by_name(pcie,name,&pcie->gicm_irqs[vector],&pcie->gicm_types[vector]))!=0)return r;
		pcie->gicm_types[vector]=IRQ_TYPE_EDGE_RISING;
		if((r=irq_set_type(pcie->gicm_irqs[vector],pcie->gicm_types[vector]))!=0)return r;
	}
	if((r=pci_msi_controller_register(tree,pcie->dev->of.node,&qcom_pcie_msi_ops,pcie))!=0)return r;
	pcie->msi_controller_registered=true;
	return 0;
}

int qcom_pcie_setup_msi(qcom_pcie*pcie){
	fdt tree=of_node_get_fdt(&pcie->dev->of);
	irq_data*parent_data;
	irq_domain*parent_domain=NULL;
	char name[8];
	int r;
	if(qcom_pcie_property_present(pcie,"qcom,msi-gicm-addr"))return qcom_pcie_setup_gicm_msi(pcie);
	r=qcom_pcie_irq_by_name(pcie,"msi",&pcie->msi_parent[0].irq,&pcie->msi_parent[0].type);
	if(!r)pcie->msi_bank_count=1;
	else if(r!=ENOENT)return r;
	else for(unsigned bank=0;bank<QCOM_PCIE_MAX_MSI_BANKS;bank++){
		snprintf(name,sizeof(name),"msi%u",bank);
		r=qcom_pcie_irq_by_name(pcie,name,&pcie->msi_parent[bank].irq,&pcie->msi_parent[bank].type);
		if(r){
			if(r!=ENOENT||!bank)return r;
			break;
		}
		pcie->msi_bank_count++;
	}
	if(!pcie->msi_bank_count)return ENODEV;
	pcie->msi_vector_count=pcie->msi_bank_count*QCOM_PCIE_MSI_PER_BANK;
	parent_data=irq_get_data(pcie->msi_parent[0].irq);
	if(parent_data)parent_domain=parent_data->domain;
	if(!parent_domain)return EPROBE_DEFER;
	pcie->msi_chip=(irq_chip){
		.name="qcom-pcie-msi",
		.data=pcie,
		.enable=qcom_pcie_msi_enable,
		.disable=qcom_pcie_msi_disable,
	};
	pcie->msi_domain=irq_domain_create(
		"qcom-pcie-msi",tree,pcie->dev->of.node,pcie->msi_vector_count,&pcie->msi_chip,
		&qcom_pcie_msi_domain_ops,pcie,parent_domain,IRQ_DOMAIN_MSI
	);
	if(!pcie->msi_domain)return errno?:ENOMEM;
	pcie->msi_doorbell=dma_alloc_coherent(pcie->dev,PAGE_SIZE,&pcie->msi_doorbell_dma);
	if(!pcie->msi_doorbell)return errno?:ENOMEM;
	if((r=pci_msi_controller_register(tree,pcie->dev->of.node,&qcom_pcie_msi_ops,pcie))!=0)return r;
	pcie->msi_controller_registered=true;
	qcom_pcie_dbi_write32(pcie,PCIE_MSI_ADDR_LO,(uint32_t)pcie->msi_doorbell_dma);
	qcom_pcie_dbi_write32(pcie,PCIE_MSI_ADDR_HI,(uint32_t)(pcie->msi_doorbell_dma>>32));
	for(unsigned bank=0;bank<pcie->msi_bank_count;bank++){
		qcom_pcie_msi_parent*parent=&pcie->msi_parent[bank];
		parent->pcie=pcie;
		parent->bank=bank;
		pcie->msi_mask[bank]=UINT32_MAX;
		qcom_pcie_dbi_write32(pcie,PCIE_MSI_INTR_MASK(bank),UINT32_MAX);
		qcom_pcie_dbi_write32(pcie,PCIE_MSI_INTR_STATUS(bank),UINT32_MAX);
		qcom_pcie_dbi_write32(pcie,PCIE_MSI_INTR_ENABLE(bank),UINT32_MAX);
		if((r=irq_register(parent->irq,qcom_pcie_msi_cascade,parent,"qcom-pcie-msi"))!=0)return r;
		parent->registered=true;
		if(parent->type!=IRQ_TYPE_NONE)
			if((r=irq_set_type(parent->irq,parent->type))!=0)return r;
		irq_enable(parent->irq);
	}
	return 0;
}
