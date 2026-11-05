#include"rockchip-iommu.h"

const rk_iommu_variant rk_iommu_v1={
	.v2=false,
	.physical_mask=UINT32_MAX,
};
const rk_iommu_variant rk_iommu_v2={
	.v2=true,
	.physical_mask=BIT(40)-1,
};

uint32_t rk_iommu_read(rk_iommu_hw*hw,unsigned index,unsigned reg){
	return mmio_read32(hw->bases[index]+reg);
}

void rk_iommu_write(
	rk_iommu_hw*hw,unsigned index,unsigned reg,uint32_t value
){
	mmio_write32(hw->bases[index]+reg,value);
}

static void rk_command(rk_iommu_hw*hw,uint32_t command){
	unsigned i;
	for(i=0;i<hw->base_count;i++)
		rk_iommu_write(hw,i,RK_MMU_COMMAND,command);
}

static bool rk_status_all(rk_iommu_hw*hw,uint32_t mask,bool set){
	unsigned i;
	for(i=0;i<hw->base_count;i++)
		if(((rk_iommu_read(hw,i,RK_MMU_STATUS)&mask)!=0)!=set)return false;
	return true;
}

static int rk_wait_status(rk_iommu_hw*hw,uint32_t mask,bool set){
	unsigned spins=RK_POLL_SPINS;
	while(!rk_status_all(hw,mask,set)){
		if(!--spins)return ETIMEDOUT;
		cpu_relax();
	}
	return 0;
}

static int rk_set_stall(rk_iommu_hw*hw,bool enable){
	if(enable&&!rk_status_all(hw,RK_MMU_STATUS_PAGING,true))return 0;
	if(rk_status_all(hw,RK_MMU_STATUS_STALL,enable))return 0;
	rk_command(hw,enable?RK_MMU_CMD_STALL:RK_MMU_CMD_UNSTALL);
	return rk_wait_status(hw,RK_MMU_STATUS_STALL,enable);
}

static uint64_t rk_decode_address(const rk_iommu_variant*variant,uint32_t entry){
	uint64_t address=entry&0xfffff000U;
	if(variant->v2){
		address|=(uint64_t)(entry&0x00000f00U)<<24;
		address|=(uint64_t)(entry&0x000000f0U)<<32;
	}
	return address;
}

static uint32_t rk_encode_address(
	const rk_iommu_variant*variant,uint64_t address
){
	uint32_t entry=(uint32_t)address&0xfffff000U;
	if(variant->v2){
		entry|=(uint32_t)((address>>24)&0x00000f00U);
		entry|=(uint32_t)((address>>32)&0x000000f0U);
	}
	return entry|RK_DTE_VALID;
}

static uint32_t rk_make_pte(
	const rk_iommu_variant*variant,uint64_t paddr,unsigned prot
){
	uint32_t pte=rk_encode_address(variant,paddr);
	if(prot&IOMMU_READ)pte|=RK_PTE_READ;
	if(prot&IOMMU_WRITE)pte|=RK_PTE_WRITE;
	return pte;
}

static inline unsigned rk_dte_index(uint64_t iova){
	return (unsigned)(iova>>RK_IOVA_DTE_SHIFT)&RK_IOVA_DTE_MASK;
}

static inline unsigned rk_pte_index(uint64_t iova){
	return (unsigned)(iova>>RK_IOVA_PTE_SHIFT)&RK_IOVA_PTE_MASK;
}

static void rk_sync_entry(device*dev,dma_addr_t dma){
	dma_sync_single_for_device(dev,dma,sizeof(uint32_t),DMA_TO_DEVICE);
}

static uint32_t*rk_alloc_page_table(
	rk_iommu_domain*domain,dma_addr_t*dma
){
	uint32_t*table=dma_alloc_coherent(domain->hw->dev,PAGE_SIZE,dma);
	if(!table)return NULL;
	if(*dma>domain->hw->variant->physical_mask){
		dma_free_coherent(domain->hw->dev,PAGE_SIZE,table,*dma);
		SETERR(ERANGE);
		return NULL;
	}
	return table;
}

static void rk_install_page_table(
	rk_iommu_domain*domain,unsigned dte,uint32_t*table,dma_addr_t dma
){
	domain->page_tables[dte]=table;
	domain->page_table_dma[dte]=dma;
	domain->directory[dte]=rk_encode_address(domain->hw->variant,dma);
	rk_sync_entry(
		domain->hw->dev,
		domain->directory_dma+(dma_addr_t)dte*sizeof(uint32_t)
	);
}

int rk_iommu_lock(rk_iommu_hw*hw){
	int r;
	do{
		r=mutex_lock(&hw->lock);
	}while(r==EINTR);
	return r;
}

iommu_domain*rk_domain_alloc(iommu_provider*provider,device*consumer,
	const iommu_fwspec*specs,unsigned int count){
	rk_iommu_hw*hw=provider?provider->private:NULL;
	rk_iommu_domain*domain;
	dma_addr_t dma;
	int r;
	(void)consumer;
	(void)specs;(void)count;
	if(unlikely(!hw))EPRET(EINVAL);
	if(unlikely((r=rk_iommu_lock(hw))!=0))EPRET(r);
	if((domain=hw->shared_domain)){
		domain->allocation_refs++;
		mutex_unlock(&hw->lock);
		return &domain->core;
	}
	if(unlikely(!(domain=zalloc(sizeof(*domain))))){
		mutex_unlock(&hw->lock);
		EPRET(ENOMEM);
	}
	domain->directory=dma_alloc_coherent(hw->dev,PAGE_SIZE,&dma);
	if(!domain->directory||dma>hw->variant->physical_mask){
		if(domain->directory)
			dma_free_coherent(hw->dev,PAGE_SIZE,domain->directory,dma);
		free(domain);
		mutex_unlock(&hw->lock);
		EPRET(ENOMEM);
	}
	domain->hw=hw;
	domain->directory_dma=dma;
	domain->allocation_refs=1;
	domain->core.private=domain;
	domain->core.aperture_start=0;
	domain->core.aperture_end=UINT32_MAX;
	spinlock_init(&domain->lock);
	hw->shared_domain=domain;
	mutex_unlock(&hw->lock);
	return &domain->core;
}

void rk_domain_free(iommu_domain*core){
	rk_iommu_domain*domain=core?core->private:NULL;
	rk_iommu_hw*hw;
	unsigned i;
	int r;
	if(!domain||(hw=domain->hw)==NULL)return;
	if(unlikely((r=rk_iommu_lock(hw))!=0))return;
	if(domain->allocation_refs>1){
		domain->allocation_refs--;
		mutex_unlock(&hw->lock);
		return;
	}
	if(domain->attach_refs){
		mutex_unlock(&hw->lock);
		return;
	}
	hw->shared_domain=NULL;
	mutex_unlock(&hw->lock);
	for(i=0;i<RK_TABLE_ENTRIES;i++)if(domain->page_tables[i])
		dma_free_coherent(hw->dev,PAGE_SIZE,domain->page_tables[i],domain->page_table_dma[i]);
	dma_free_coherent(hw->dev,PAGE_SIZE,domain->directory,domain->directory_dma);
	free(domain);
}

static int rk_reset(rk_iommu_hw*hw){
	unsigned i,spins;
	if(hw->reset_disabled)return 0;
	rk_command(hw,RK_MMU_CMD_RESET);
	for(spins=RK_POLL_SPINS;spins;spins--){
		for(i=0;i<hw->base_count;i++)
			if(rk_iommu_read(hw,i,RK_MMU_DTE_ADDR)!=0)break;
		if(i==hw->base_count)return 0;
		cpu_relax();
	}
	return ETIMEDOUT;
}

static int rk_enable(rk_iommu_domain*domain){
	rk_iommu_hw*hw=domain->hw;
	uint32_t directory=rk_encode_address(hw->variant,domain->directory_dma);
	unsigned i;
	int r,unstall_r;
	if((r=rk_set_stall(hw,true))!=0)return r;
	if((r=rk_reset(hw))!=0)goto out_unstall;
	for(i=0;i<hw->base_count;i++){
		rk_iommu_write(hw,i,RK_MMU_DTE_ADDR,directory);
		rk_iommu_write(hw,i,RK_MMU_COMMAND,RK_MMU_CMD_ZAP);
		rk_iommu_write(hw,i,RK_MMU_INT_CLEAR,UINT32_MAX);
		rk_iommu_write(hw,i,RK_MMU_INT_MASK,RK_MMU_IRQ_MASK);
	}
	rk_command(hw,RK_MMU_CMD_ENABLE);
	r=rk_wait_status(hw,RK_MMU_STATUS_PAGING,true);
	out_unstall:
	unstall_r=rk_set_stall(hw,false);
	return r?:unstall_r;
}

int rk_disable(rk_iommu_hw*hw){
	unsigned i;
	int r,disable_r,unstall_r;
	r=rk_set_stall(hw,true);
	rk_command(hw,RK_MMU_CMD_DISABLE);
	disable_r=rk_wait_status(hw,RK_MMU_STATUS_PAGING,false);
	if(!disable_r){
		for(i=0;i<hw->base_count;i++){
			rk_iommu_write(hw,i,RK_MMU_INT_MASK,0);
			rk_iommu_write(hw,i,RK_MMU_DTE_ADDR,0);
		}
	}
	unstall_r=rk_set_stall(hw,false);
	return r?:disable_r?:unstall_r;
}

int rk_attach(
	iommu_domain*core,device*consumer,
	const iommu_fwspec*specs,unsigned count
){
	rk_iommu_domain*domain=core?core->private:NULL;
	rk_iommu_hw*hw;
	unsigned i;
	int r=0;
	(void)consumer;
	if(unlikely(!domain||!(hw=domain->hw)||!specs||!count))return EINVAL;
	for(i=0;i<count;i++){
		if(specs[i].args_count)return EINVAL;
	}
	if(unlikely((r=rk_iommu_lock(hw))!=0))return r;
	if(hw->shared_domain!=domain)r=EINVAL;
	else if(!domain->attach_refs&&(r=rk_enable(domain))==0)
		domain->attach_refs=1;
	else if(!r)domain->attach_refs++;
	mutex_unlock(&hw->lock);
	return r;
}

int rk_detach(iommu_domain*core,device*consumer){
	rk_iommu_domain*domain=core?core->private:NULL;
	rk_iommu_hw*hw;
	int r;
	(void)consumer;
	if(!domain||(hw=domain->hw)==NULL)return EINVAL;
	if(unlikely((r=rk_iommu_lock(hw))!=0))return r;
	if(domain->attach_refs>1)domain->attach_refs--;
	else if(domain->attach_refs==1){
		r=rk_disable(hw);
		if(!r)domain->attach_refs=0;
		else dev_err(hw->dev,"failed to disable detached IOMMU: %s",strerror(r));
	}else r=ENOENT;
	mutex_unlock(&hw->lock);
	return r;
}

int rk_map(
	iommu_domain*core,uint64_t iova,uint64_t paddr,
	size_t size,unsigned prot
){
	rk_iommu_domain*domain=core?core->private:NULL;
	uint32_t*table,*spare=NULL;
	dma_addr_t spare_dma=UINT64_MAX;
	size_t mapped=0;
	unsigned dte,pte;
	int r=0;
	if(
		unlikely(!domain||!size||(iova|paddr|size)&(PAGE_SIZE-1))
	)return EINVAL;
	if(
		iova>UINT32_MAX||size-1>UINT32_MAX-iova||
		paddr>domain->hw->variant->physical_mask||
		size-1>domain->hw->variant->physical_mask-paddr
	)return ERANGE;
	spinlock_lock(&domain->lock);
	while(mapped<size){
		dte=rk_dte_index(iova+mapped);
		pte=rk_pte_index(iova+mapped);
		if(!(table=domain->page_tables[dte])){
			if(!spare){
				spinlock_unlock(&domain->lock);
				spare=rk_alloc_page_table(domain,&spare_dma);
				r=spare?0:(errno?:ENOMEM);
				spinlock_lock(&domain->lock);
				if(r)break;
				continue;
			}
			rk_install_page_table(domain,dte,spare,spare_dma);
			table=spare;
			spare=NULL;
			spare_dma=UINT64_MAX;
		}
		if(table[pte]&RK_PTE_VALID){
			r=EEXIST;
			break;
		}
		table[pte]=rk_make_pte(domain->hw->variant,paddr+mapped,prot);
		rk_sync_entry(
			domain->hw->dev,
			domain->page_table_dma[dte]+(dma_addr_t)pte*sizeof(uint32_t)
		);
		mapped+=PAGE_SIZE;
	}
	if(r){
		while(mapped){
			mapped-=PAGE_SIZE;
			dte=rk_dte_index(iova+mapped);
			pte=rk_pte_index(iova+mapped);
			domain->page_tables[dte][pte]&=~RK_PTE_VALID;
			rk_sync_entry(
				domain->hw->dev,
				domain->page_table_dma[dte]+(dma_addr_t)pte*sizeof(uint32_t)
			);
		}
	}
	spinlock_unlock(&domain->lock);
	if(spare)dma_free_coherent(domain->hw->dev,PAGE_SIZE,spare,spare_dma);
	return r;
}

size_t rk_unmap(iommu_domain*core,uint64_t iova,size_t size){
	rk_iommu_domain*domain=core?core->private:NULL;
	uint32_t*table;
	unsigned dte,pte;
	size_t unmapped=0;
	if(
		unlikely(
			!domain||!size||(iova|size)&(PAGE_SIZE-1)||
			iova>UINT32_MAX||size-1>UINT32_MAX-iova
		)
	)return 0;
	spinlock_lock(&domain->lock);
	while(unmapped<size){
		dte=rk_dte_index(iova+unmapped);
		pte=rk_pte_index(iova+unmapped);
		if(!(table=domain->page_tables[dte])||!(table[pte]&RK_PTE_VALID))break;
		table[pte]&=~RK_PTE_VALID;
		rk_sync_entry(
			domain->hw->dev,
			domain->page_table_dma[dte]+(dma_addr_t)pte*sizeof(uint32_t)
		);
		unmapped+=PAGE_SIZE;
	}
	spinlock_unlock(&domain->lock);
	return unmapped;
}

uint64_t rk_iova_to_phys(iommu_domain*core,uint64_t iova){
	rk_iommu_domain*domain=core?core->private:NULL;
	uint32_t*table,pte;
	uint64_t phys=UINT64_MAX;
	unsigned dte;
	if(!domain||iova>UINT32_MAX)return UINT64_MAX;
	spinlock_lock(&domain->lock);
	dte=rk_dte_index(iova);
	table=domain->page_tables[dte];
	if(table&&(pte=table[rk_pte_index(iova)])&RK_PTE_VALID)
		phys=rk_decode_address(domain->hw->variant,pte)|(iova&(PAGE_SIZE-1));
	spinlock_unlock(&domain->lock);
	return phys;
}
