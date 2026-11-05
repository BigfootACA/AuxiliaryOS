#define TAG "sun50i-iommu"
#include"sun50i-iommu.h"

uint32_t sun50i_read(sun50i_iommu_hw*hw,unsigned reg){
	return mmio_read32(hw->base+reg);
}

void sun50i_write(
	sun50i_iommu_hw*hw,unsigned reg,uint32_t value
){
	mmio_write32(hw->base+reg,value);
}

static int sun50i_lock(sun50i_iommu_hw*hw){
	int r;
	do{
		r=mutex_lock(&hw->lifecycle_lock);
	}while(r==EINTR);
	return r;
}

static inline unsigned sun50i_dte_index(uint64_t iova){
	return (unsigned)(iova>>20)&0xfffU;
}

static inline unsigned sun50i_pte_index(uint64_t iova){
	return (unsigned)(iova>>12)&0xffU;
}

static bool sun50i_dte_valid(uint32_t dte){
	return (dte&3U)==SUN50I_DTE_VALID;
}

static uint32_t sun50i_make_dte(dma_addr_t dma){
	return ((uint32_t)dma&SUN50I_DTE_ADDRESS_MASK)|SUN50I_DTE_VALID;
}

static uint32_t sun50i_make_pte(uint64_t paddr,unsigned prot){
	unsigned aci;
	if((prot&(IOMMU_READ|IOMMU_WRITE))==(IOMMU_READ|IOMMU_WRITE))
		aci=SUN50I_ACI_READ_WRITE;
	else if(prot&IOMMU_READ)
		aci=SUN50I_ACI_READ;
	else if(prot&IOMMU_WRITE)
		aci=SUN50I_ACI_WRITE;
	else
		aci=SUN50I_ACI_NONE;
	return ((uint32_t)paddr&SUN50I_PTE_ADDRESS_MASK)|SUN50I_PTE_VALID|
		((aci<<SUN50I_PTE_ACI_SHIFT)&SUN50I_PTE_ACI_MASK);
}

static void sun50i_sync_directory(sun50i_iommu_domain*domain,unsigned dte){
	dma_sync_single_for_device(
		domain->hw->dev,
		domain->directory_dma+(dma_addr_t)dte*sizeof(uint32_t),
		sizeof(uint32_t),DMA_TO_DEVICE
	);
}

static void sun50i_sync_pte(
	sun50i_iommu_domain*domain,unsigned dte,unsigned pte
){
	dma_sync_single_for_device(
		domain->hw->dev,
		domain->page_table_dma[dte]+(dma_addr_t)pte*sizeof(uint32_t),
		sizeof(uint32_t),DMA_TO_DEVICE
	);
}

static uint32_t*sun50i_alloc_page_table(
	sun50i_iommu_domain*domain,dma_addr_t*dma
){
	uint32_t*table=dma_alloc_coherent(domain->hw->dev,SUN50I_PT_SIZE,dma);
	if(!table)return NULL;
	if(
		*dma>UINT32_MAX-SUN50I_PT_SIZE+1U||
		(*dma&~(dma_addr_t)SUN50I_DTE_ADDRESS_MASK)
	){
		dma_free_coherent(domain->hw->dev,SUN50I_PT_SIZE,table,*dma);
		SETERR(ERANGE);
		return NULL;
	}
	return table;
}

static int sun50i_wait_clear(sun50i_iommu_hw*hw,unsigned reg){
	unsigned spins=SUN50I_POLL_SPINS;
	while(sun50i_read(hw,reg)){
		if(!--spins)return ETIMEDOUT;
		cpu_relax();
	}
	return 0;
}

static int sun50i_flush_locked(sun50i_iommu_hw*hw){
	sun50i_write(
		hw,SUN50I_TLB_FLUSH_REG,
		SUN50I_TLB_FLUSH_PTW|SUN50I_TLB_FLUSH_MACRO|
		SUN50I_TLB_FLUSH_MICRO_ALL
	);
	return sun50i_wait_clear(hw,SUN50I_TLB_FLUSH_REG);
}

static void sun50i_program_permissions(sun50i_iommu_hw*hw){
	uint32_t none=0,read_only=0,write_only=0;
	unsigned master;
	for(master=0;master<SUN50I_MASTER_COUNT;master++){
		none|=SUN50I_DM_RD_UNAVAILABLE(SUN50I_ACI_NONE,master)|
			SUN50I_DM_WR_UNAVAILABLE(SUN50I_ACI_NONE,master);
		read_only|=SUN50I_DM_WR_UNAVAILABLE(SUN50I_ACI_READ,master);
		write_only|=SUN50I_DM_RD_UNAVAILABLE(SUN50I_ACI_WRITE,master);
	}
	sun50i_write(hw,SUN50I_DM_AUT_CTRL_REG(SUN50I_ACI_NONE),none);
	/* READ and WRITE share one register in its low/high half. */
	sun50i_write(
		hw,SUN50I_DM_AUT_CTRL_REG(SUN50I_ACI_READ),
		read_only|write_only
	);
}

static int sun50i_enable(sun50i_iommu_domain*domain){
	sun50i_iommu_hw*hw=domain->hw;
	uintn_t flags;
	int r;
	if(hw->enabled)return 0;
	if((r=reset_control_deassert(hw->reset))!=0)return r;
	hw->reset_deasserted=true;
	if((r=clk_prepare_enable(hw->clock))!=0)goto fail_reset;
	hw->clock_enabled=true;
	flags=spinlock_lock_irqsave(&hw->register_lock);
	sun50i_write(hw,SUN50I_TTB_REG,(uint32_t)domain->directory_dma);
	sun50i_write(hw,SUN50I_TLB_PREFETCH_REG,SUN50I_TLB_PREFETCH_ALL);
	sun50i_write(hw,SUN50I_BYPASS_REG,0);
	sun50i_write(hw,SUN50I_INT_CLEAR_REG,UINT32_MAX);
	sun50i_write(hw,SUN50I_INT_ENABLE_REG,SUN50I_INT_MASK);
	sun50i_program_permissions(hw);
	r=sun50i_flush_locked(hw);
	if(!r){
		sun50i_write(hw,SUN50I_AUTO_GATING_REG,SUN50I_AUTO_GATING_ENABLE);
		sun50i_write(hw,SUN50I_ENABLE_REG,SUN50I_ENABLE);
		hw->enabled=true;
	}
	spinlock_unlock_irqrestore(&hw->register_lock,flags);
	if(!r)return 0;
	clk_disable_unprepare(hw->clock);
	hw->clock_enabled=false;
	fail_reset:
	(void)reset_control_assert(hw->reset);
	hw->reset_deasserted=false;
	return r;
}

void sun50i_disable(sun50i_iommu_hw*hw){
	uintn_t flags;
	if(hw->clock_enabled){
		flags=spinlock_lock_irqsave(&hw->register_lock);
		sun50i_write(hw,SUN50I_INT_ENABLE_REG,0);
		sun50i_write(hw,SUN50I_ENABLE_REG,0);
		sun50i_write(hw,SUN50I_TTB_REG,0);
		hw->enabled=false;
		spinlock_unlock_irqrestore(&hw->register_lock,flags);
		clk_disable_unprepare(hw->clock);
		hw->clock_enabled=false;
	}
	if(hw->reset_deasserted){
		(void)reset_control_assert(hw->reset);
		hw->reset_deasserted=false;
	}
}

iommu_domain*sun50i_domain_alloc(
	iommu_provider*provider,device*consumer,const iommu_fwspec*specs,unsigned int count
){
	sun50i_iommu_hw*hw=provider?provider->private:NULL;
	sun50i_iommu_domain*domain;
	dma_addr_t allocation_dma,dma;
	uintptr_t offset;
	int r;
	(void)consumer;
	(void)specs;(void)count;
	if(unlikely(!hw))EPRET(EINVAL);
	if(unlikely((r=sun50i_lock(hw))!=0))EPRET(r);
	if((domain=hw->shared_domain)){
		domain->allocation_refs++;
		mutex_unlock(&hw->lifecycle_lock);
		return &domain->core;
	}
	if(unlikely(!(domain=zalloc(sizeof(*domain)))))goto fail_nomem;
	domain->page_tables=zalloc(SUN50I_DT_ENTRIES*sizeof(*domain->page_tables));
	if(unlikely(!domain->page_tables))goto fail_domain;
	domain->page_table_dma=zalloc(SUN50I_DT_ENTRIES*sizeof(*domain->page_table_dma));
	if(unlikely(!domain->page_table_dma))goto fail_tables;
	domain->directory_allocation=dma_alloc_coherent(
		hw->dev,SUN50I_DT_ALLOC_SIZE,&allocation_dma
	);
	if(!domain->directory_allocation)goto fail_dma_array;
	dma=round_up(allocation_dma,(dma_addr_t)SUN50I_DT_SIZE);
	offset=(uintptr_t)(dma-allocation_dma);
	if(
		dma>UINT32_MAX-SUN50I_DT_SIZE+1U||
		offset>SUN50I_DT_ALLOC_SIZE-SUN50I_DT_SIZE
	){
		dma_free_coherent(
			hw->dev,SUN50I_DT_ALLOC_SIZE,
			domain->directory_allocation,allocation_dma
		);
		goto fail_dma_array;
	}
	domain->directory=(uint32_t*)((uint8_t*)domain->directory_allocation+offset);
	domain->hw=hw;
	domain->directory_dma=dma;
	domain->directory_allocation_dma=allocation_dma;
	domain->allocation_refs=1;
	domain->core.private=domain;
	domain->core.aperture_start=0;
	domain->core.aperture_end=UINT32_MAX;
	spinlock_init(&domain->lock);
	hw->shared_domain=domain;
	mutex_unlock(&hw->lifecycle_lock);
	return &domain->core;
	fail_dma_array:
	free(domain->page_table_dma);
	fail_tables:
	free(domain->page_tables);
	fail_domain:
	free(domain);
	fail_nomem:
	mutex_unlock(&hw->lifecycle_lock);
	EPRET(ENOMEM);
}

void sun50i_domain_free(iommu_domain*core){
	sun50i_iommu_domain*domain=core?core->private:NULL;
	sun50i_iommu_hw*hw;
	unsigned i;
	int r;
	if(!domain||(hw=domain->hw)==NULL)return;
	if((r=sun50i_lock(hw))!=0)return;
	if(domain->allocation_refs>1){
		domain->allocation_refs--;
		mutex_unlock(&hw->lifecycle_lock);
		return;
	}
	if(domain->attach_refs){
		mutex_unlock(&hw->lifecycle_lock);
		return;
	}
	hw->shared_domain=NULL;
	mutex_unlock(&hw->lifecycle_lock);
	for(i=0;i<SUN50I_DT_ENTRIES;i++)if(domain->page_tables[i])
		dma_free_coherent(hw->dev,SUN50I_PT_SIZE,domain->page_tables[i],domain->page_table_dma[i]);
	dma_free_coherent(
		hw->dev,SUN50I_DT_ALLOC_SIZE,
		domain->directory_allocation,domain->directory_allocation_dma
	);
	free(domain->page_table_dma);
	free(domain->page_tables);
	free(domain);
}

int sun50i_attach(
	iommu_domain*core,device*consumer,
	const iommu_fwspec*specs,unsigned count
){
	sun50i_iommu_domain*domain=core?core->private:NULL;
	sun50i_iommu_hw*hw;
	unsigned i;
	int r;
	(void)consumer;
	if(unlikely(!domain||!(hw=domain->hw)||!specs||!count))return EINVAL;
	for(i=0;i<count;i++){
		if(
			specs[i].args_count!=1||
			specs[i].args[0]>=SUN50I_MASTER_COUNT
		)return EINVAL;
	}
	if((r=sun50i_lock(hw))!=0)return r;
	if(hw->shared_domain!=domain)r=EINVAL;
	else if(!domain->attach_refs){
		r=sun50i_enable(domain);
		if(!r)domain->attach_refs=1;
	}else{
		domain->attach_refs++;
		r=0;
	}
	mutex_unlock(&hw->lifecycle_lock);
	return r;
}

int sun50i_detach(iommu_domain*core,device*consumer){
	sun50i_iommu_domain*domain=core?core->private:NULL;
	sun50i_iommu_hw*hw;
	int r;
	(void)consumer;
	if(!domain||(hw=domain->hw)==NULL)return EINVAL;
	if((r=sun50i_lock(hw))!=0)return r;
	if(domain->attach_refs>1)domain->attach_refs--;
	else if(domain->attach_refs==1){
		sun50i_disable(hw);
		domain->attach_refs=0;
	}else r=ENOENT;
	mutex_unlock(&hw->lifecycle_lock);
	return r;
}

int sun50i_map(
	iommu_domain*core,uint64_t iova,uint64_t paddr,
	size_t size,unsigned prot
){
	sun50i_iommu_domain*domain=core?core->private:NULL;
	uint32_t*table,*spare=NULL;
	dma_addr_t spare_dma=UINT64_MAX;
	size_t mapped=0;
	unsigned dte,pte;
	int r=0;
	if(
		unlikely(!domain||!size||((iova|paddr|size)&(PAGE_SIZE-1)))
	)
		return EINVAL;
	if(
		iova>UINT32_MAX||size-1>UINT32_MAX-iova||paddr>UINT32_MAX||
		size-1>UINT32_MAX-paddr
	)return ERANGE;
	spinlock_lock(&domain->lock);
	while(mapped<size){
		dte=sun50i_dte_index(iova+mapped);
		pte=sun50i_pte_index(iova+mapped);
		if(!(table=domain->page_tables[dte])){
			if(!spare){
				spinlock_unlock(&domain->lock);
				spare=sun50i_alloc_page_table(domain,&spare_dma);
				r=spare?0:(errno?:ENOMEM);
				spinlock_lock(&domain->lock);
				if(r)break;
				continue;
			}
			domain->page_tables[dte]=spare;
			domain->page_table_dma[dte]=spare_dma;
			domain->directory[dte]=sun50i_make_dte(spare_dma);
			sun50i_sync_directory(domain,dte);
			table=spare;
			spare=NULL;
			spare_dma=UINT64_MAX;
		}
		if(table[pte]&SUN50I_PTE_VALID){
			r=EEXIST;
			break;
		}
		table[pte]=sun50i_make_pte(paddr+mapped,prot);
		sun50i_sync_pte(domain,dte,pte);
		mapped+=PAGE_SIZE;
	}
	if(r){
		while(mapped){
			mapped-=PAGE_SIZE;
			dte=sun50i_dte_index(iova+mapped);
			pte=sun50i_pte_index(iova+mapped);
			domain->page_tables[dte][pte]=0;
			sun50i_sync_pte(domain,dte,pte);
		}
	}
	spinlock_unlock(&domain->lock);
	if(spare)dma_free_coherent(domain->hw->dev,SUN50I_PT_SIZE,spare,spare_dma);
	return r;
}

size_t sun50i_unmap(iommu_domain*core,uint64_t iova,size_t size){
	sun50i_iommu_domain*domain=core?core->private:NULL;
	uint32_t*table;
	size_t unmapped=0;
	unsigned dte,pte;
	if(
		unlikely(
			!domain||!size||((iova|size)&(PAGE_SIZE-1))||
			iova>UINT32_MAX||size-1>UINT32_MAX-iova
		)
	)return 0;
	spinlock_lock(&domain->lock);
	while(unmapped<size){
		dte=sun50i_dte_index(iova+unmapped);
		pte=sun50i_pte_index(iova+unmapped);
		table=domain->page_tables[dte];
		if(
			!table||!sun50i_dte_valid(domain->directory[dte])||
			!(table[pte]&SUN50I_PTE_VALID)
		)break;
		table[pte]=0;
		sun50i_sync_pte(domain,dte,pte);
		unmapped+=PAGE_SIZE;
	}
	spinlock_unlock(&domain->lock);
	return unmapped;
}

uint64_t sun50i_iova_to_phys(iommu_domain*core,uint64_t iova){
	sun50i_iommu_domain*domain=core?core->private:NULL;
	uint32_t*table,pte;
	uint64_t phys=UINT64_MAX;
	unsigned dte;
	if(!domain||iova>UINT32_MAX)return UINT64_MAX;
	spinlock_lock(&domain->lock);
	dte=sun50i_dte_index(iova);
	table=domain->page_tables[dte];
	if(
		table&&sun50i_dte_valid(domain->directory[dte])&&
		(pte=table[sun50i_pte_index(iova)])&SUN50I_PTE_VALID
	)
		phys=(pte&SUN50I_PTE_ADDRESS_MASK)|(iova&(PAGE_SIZE-1));
	spinlock_unlock(&domain->lock);
	return phys;
}

void sun50i_flush_all(iommu_domain*core){
	sun50i_iommu_domain*domain=core?core->private:NULL;
	sun50i_iommu_hw*hw;
	uintn_t flags;
	int r;
	if(!domain||(hw=domain->hw)==NULL||(r=sun50i_lock(hw))!=0)return;
	if(hw->enabled){
		flags=spinlock_lock_irqsave(&hw->register_lock);
		r=sun50i_flush_locked(hw);
		spinlock_unlock_irqrestore(&hw->register_lock,flags);
		if(r)dev_warn(hw->dev,"TLB flush timed out");
	}
	mutex_unlock(&hw->lifecycle_lock);
}
