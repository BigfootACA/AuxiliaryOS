#define TAG "arm-smmu-v3"
#include"arm-smmu-v3.h"

uint32_t smmuv3_read(smmuv3_hw*hw,uint32_t reg){
	return mmio_read32(hw->base+reg);
}

void smmuv3_write(smmuv3_hw*hw,uint32_t reg,uint32_t value){
	mmio_write32(hw->base+reg,value);
}

void smmuv3_writeq(smmuv3_hw*hw,uint32_t reg,uint64_t value){
	mmio_write64(hw->base+reg,value);
}

int smmuv3_write_sync(smmuv3_hw*hw,uint32_t reg,uint32_t ack,uint32_t value){
	smmuv3_write(hw,reg,value);
	for(unsigned timeout=0;timeout<1000000U;timeout++){
		if(smmuv3_read(hw,ack)==value)return 0;
		cpu_relax();
	}
	return ETIMEDOUT;
}

int smmuv3_update_gbpa(smmuv3_hw*hw,uint32_t set,uint32_t clear){
	uint32_t value;
	for(unsigned timeout=0;timeout<1000000U;timeout++){
		value=smmuv3_read(hw,SMMUV3_GBPA);
		if(!(value&SMMUV3_GBPA_UPDATE))goto update;
		cpu_relax();
	}
	return ETIMEDOUT;
update:
	value=(value&~clear)|set|SMMUV3_GBPA_UPDATE;
	smmuv3_write(hw,SMMUV3_GBPA,value);
	for(unsigned timeout=0;timeout<1000000U;timeout++){
		if(!(smmuv3_read(hw,SMMUV3_GBPA)&SMMUV3_GBPA_UPDATE))return 0;
		cpu_relax();
	}
	return ETIMEDOUT;
}

uint32_t smmuv3_queue_mask(const smmuv3_queue*queue){
	return BIT(queue->log2_entries+1U)-1U;
}

uint32_t smmuv3_queue_entries(const smmuv3_queue*queue){
	return BIT(queue->log2_entries);
}

int smmuv3_queue_alloc(smmuv3_hw*hw,smmuv3_queue*queue,unsigned log2_entries,unsigned dwords){
	size_t entry_size;
	if(!hw||!queue||log2_entries<1U||!dwords)return EINVAL;
	entry_size=(size_t)dwords*sizeof(uint64_t);
	log2_entries=MIN(log2_entries,8U);
	/* Keep the coherent ring within page alignment so Q_BASE natural alignment is met. */
	while(log2_entries>1U&&((size_t)BIT(log2_entries)*entry_size)>PAGE_SIZE)log2_entries--;
	queue->log2_entries=(uint8_t)log2_entries;
	queue->entry_dwords=(uint8_t)dwords;
	queue->bytes=(size_t)smmuv3_queue_entries(queue)*entry_size;
	queue->base=dma_alloc_coherent(hw->dev,queue->bytes,&queue->dma);
	if(!queue->base)return ENOMEM;
	if(queue->dma&((dma_addr_t)queue->bytes-1U)){
		dma_free_coherent(hw->dev,queue->bytes,queue->base,queue->dma);
		memset(queue,0,sizeof(*queue));
		return EINVAL;
	}
	return 0;
}

void smmuv3_queue_free(smmuv3_hw*hw,smmuv3_queue*queue){
	if(queue->base)dma_free_coherent(hw->dev,queue->bytes,queue->base,queue->dma);
	memset(queue,0,sizeof(*queue));
}

static uint64_t smmuv3_sync_command(void){
	return SMMUV3_CMDQ_OP_SYNC|SMMUV3_CMDQ_SYNC_CS_SEV|SMMUV3_CMDQ_SYNC_MSH_ISH|SMMUV3_CMDQ_SYNC_MEMATTR_OIWB;
}

bool smmuv3_cmdq_recover_locked(smmuv3_hw*hw,uint32_t raw_cons){
	smmuv3_queue*queue=&hw->cmdq;
	uint32_t error=(raw_cons&SMMUV3_CMDQ_CONS_ERR)>>24;
	uint32_t active,gerror,gerrorn;
	uint64_t*entry;
	if(!error)return false;
	entry=queue->base+(raw_cons&(smmuv3_queue_entries(queue)-1U))*queue->entry_dwords;
	if(error==SMMUV3_CMDQ_ERR_ABORT)dev_warn(hw->dev,"command queue fetch aborted; retrying");
	else if(error==SMMUV3_CMDQ_ERR_ATC_TIMEOUT)dev_warn(hw->dev,"command queue ATC invalidation timed out; retrying");
	else{
		dma_sync_single_for_cpu(
			hw->dev,queue->dma+(dma_addr_t)(entry-queue->base)*sizeof(uint64_t),
			queue->entry_dwords*sizeof(uint64_t),DMA_BIDIRECTIONAL
		);
		dev_error(hw->dev,"command queue error %u at %#llx/%#llx; skipping",error,(unsigned long long)entry[0],(unsigned long long)entry[1]);
		entry[0]=smmuv3_sync_command();
		entry[1]=0;
		dma_sync_single_for_device(
			hw->dev,queue->dma+(dma_addr_t)(entry-queue->base)*sizeof(uint64_t),
			queue->entry_dwords*sizeof(uint64_t),DMA_TO_DEVICE
		);
	}
	gerror=smmuv3_read(hw,SMMUV3_GERROR);
	gerrorn=smmuv3_read(hw,SMMUV3_GERRORN);
	active=(gerror^gerrorn)&SMMUV3_GERROR_ERR_MASK;
	if(active)smmuv3_write(hw,SMMUV3_GERRORN,gerror);
	return true;
}

static int smmuv3_cmd_insert(smmuv3_hw*hw,uint64_t word0,uint64_t word1){
	smmuv3_queue*queue=&hw->cmdq;
	uint32_t entries=smmuv3_queue_entries(queue),mask=smmuv3_queue_mask(queue);
	uint32_t raw_cons;
	uint64_t*entry;
	for(unsigned timeout=0;timeout<1000000U;timeout++){
		raw_cons=smmuv3_read(hw,SMMUV3_CMDQ_CONS);
		(void)smmuv3_cmdq_recover_locked(hw,raw_cons);
		queue->consumer=raw_cons&mask;
		if((queue->producer^queue->consumer)!=entries)break;
		if(timeout==999999U)return ETIMEDOUT;
		cpu_relax();
	}
	entry=queue->base+(queue->producer&(entries-1U))*queue->entry_dwords;
	entry[0]=word0;
	entry[1]=word1;
	dma_sync_single_for_device(
		hw->dev,queue->dma+(dma_addr_t)(entry-queue->base)*sizeof(uint64_t),
		queue->entry_dwords*sizeof(uint64_t),DMA_TO_DEVICE
	);
	queue->producer=(queue->producer+1U)&mask;
	smmuv3_write(hw,SMMUV3_CMDQ_PROD,queue->producer);
	return 0;
}

int smmuv3_command(smmuv3_hw*hw,uint64_t word0,uint64_t word1,bool sync){
	smmuv3_queue*queue=&hw->cmdq;
	uint32_t mask=smmuv3_queue_mask(queue);
	uint32_t raw_cons;
	uintn_t flags;
	int r;
	flags=spinlock_lock_irqsave(&hw->cmd_lock);
	if((r=smmuv3_cmd_insert(hw,word0,word1))!=0)goto out;
	if(sync&&(r=smmuv3_cmd_insert(hw,smmuv3_sync_command(),0))==0)
		for(unsigned timeout=0;timeout<1000000U;timeout++){
			raw_cons=smmuv3_read(hw,SMMUV3_CMDQ_CONS);
			(void)smmuv3_cmdq_recover_locked(hw,raw_cons);
			queue->consumer=raw_cons&mask;
			if(queue->consumer==queue->producer)break;
			if(timeout==999999U)r=ETIMEDOUT;
			cpu_relax();
		}
out:
	spinlock_unlock_irqrestore(&hw->cmd_lock,flags);
	return r;
}

int smmuv3_cfgi_ste(smmuv3_hw*hw,uint32_t sid){
	return smmuv3_command(hw,SMMUV3_CMDQ_OP_CFGI_STE|((uint64_t)sid<<32),SMMUV3_CMDQ_CFGI_LEAF,true);
}

int smmuv3_flush_domain(smmuv3_domain*domain){
	if(!domain||!domain->attach_refs)return 0;
	return smmuv3_command(domain->hw,SMMUV3_CMDQ_OP_TLBI_NH_ASID|((uint64_t)domain->asid<<48),0,true);
}

void smmuv3_flush_all(iommu_domain*core){
	smmuv3_domain*domain=core?core->private:NULL;
	if(domain)(void)smmuv3_flush_domain(domain);
}

int smmuv3_lock(smmuv3_hw*hw){
	int r;
	do{
		r=mutex_lock(&hw->lock);
	}while(r==EINTR);
	return r;
}

void smmuv3_init_abort_stes(uint64_t*stes,unsigned count){
	memset(stes,0,(size_t)count*SMMUV3_STE_SIZE);
	for(unsigned index=0;index<count;index++)stes[(size_t)index*SMMUV3_STE_DWORDS]=SMMUV3_STE_VALID|SMMUV3_STE_CFG_ABORT;
}

int smmuv3_alloc_stream_table(smmuv3_hw*hw){
	if(hw->sid_bits>25U)return E2BIG;
	hw->two_level=hw->two_level_supported&&hw->sid_bits>SMMUV3_STRTAB_SPLIT;
	if(hw->two_level){
		hw->l1_count=BIT(hw->sid_bits-SMMUV3_STRTAB_SPLIT);
		hw->stream_bytes=(size_t)hw->l1_count*sizeof(uint64_t);
		hw->stream_table=dma_alloc_coherent(hw->dev,hw->stream_bytes,&hw->stream_dma);
		if(!hw->stream_table)return ENOMEM;
		if(hw->stream_dma&0x3fU){
			dma_free_coherent(hw->dev,hw->stream_bytes,hw->stream_table,hw->stream_dma);
			hw->stream_table=NULL;
			return EINVAL;
		}
		hw->l2_tables=zalloc((size_t)hw->l1_count*sizeof(*hw->l2_tables));
		if(!hw->l2_tables){
			dma_free_coherent(hw->dev,hw->stream_bytes,hw->stream_table,hw->stream_dma);
			hw->stream_table=NULL;
			return ENOMEM;
		}
	}else{
		unsigned entries=BIT(hw->sid_bits);
		if((size_t)entries>SIZE_MAX/SMMUV3_STE_SIZE)return EOVERFLOW;
		hw->stream_bytes=(size_t)BIT(hw->sid_bits)*SMMUV3_STE_SIZE;
		hw->stream_table=dma_alloc_coherent(hw->dev,hw->stream_bytes,&hw->stream_dma);
		if(!hw->stream_table)return ENOMEM;
		if(hw->stream_dma&0x3fU){
			dma_free_coherent(hw->dev,hw->stream_bytes,hw->stream_table,hw->stream_dma);
			hw->stream_table=NULL;
			return EINVAL;
		}
		smmuv3_init_abort_stes(hw->stream_table,entries);
	}
	dma_sync_single_for_device(hw->dev,hw->stream_dma,hw->stream_bytes,DMA_TO_DEVICE);
	return 0;
}

void smmuv3_free_stream_table(smmuv3_hw*hw){
	if(hw->l2_tables)for(unsigned index=0;index<hw->l1_count;index++){
		smmuv3_l2*l2=hw->l2_tables[index];
		if(!l2)continue;
		dma_free_coherent(hw->dev,(size_t)SMMUV3_L2_ENTRIES*SMMUV3_STE_SIZE,l2->stes,l2->dma);
		free(l2);
	}
	free(hw->l2_tables);
	hw->l2_tables=NULL;
	if(hw->stream_table)dma_free_coherent(hw->dev,hw->stream_bytes,hw->stream_table,hw->stream_dma);
	hw->stream_table=NULL;
	hw->stream_bytes=0;
	hw->l1_count=0;
}
