#define TAG "arm-smmu-v3"
#include"arm-smmu-v3.h"
#include<kernel/time/timer.h>

uint32_t smmuv3_read(smmuv3_hw*hw,uint32_t reg){
	if(hw->test_ops&&hw->test_ops->read32)
		return hw->test_ops->read32(hw->test_context,reg);
	return mmio_read32(hw->base+reg);
}

void smmuv3_write(smmuv3_hw*hw,uint32_t reg,uint32_t value){
	if(hw->test_ops&&hw->test_ops->write32){
		hw->test_ops->write32(hw->test_context,reg,value);
		return;
	}
	mmio_write32(hw->base+reg,value);
}

void smmuv3_writeq(smmuv3_hw*hw,uint32_t reg,uint64_t value){
	if(hw->test_ops&&hw->test_ops->write64){
		hw->test_ops->write64(hw->test_context,reg,value);
		return;
	}
	mmio_write64(hw->base+reg,value);
}

uint32_t smmuv3_page1_read(smmuv3_hw*hw,uint32_t reg){
	if(hw->test_ops&&hw->test_ops->read32)
		return hw->test_ops->read32(
			hw->test_context,(uint32_t)hw->page1_offset+reg
		);
	return mmio_read32(hw->page1+reg);
}

void smmuv3_page1_write(smmuv3_hw*hw,uint32_t reg,uint32_t value){
	if(hw->test_ops&&hw->test_ops->write32){
		hw->test_ops->write32(
			hw->test_context,(uint32_t)hw->page1_offset+reg,value
		);
		return;
	}
	mmio_write32(hw->page1+reg,value);
}

void*smmuv3_dma_alloc(smmuv3_hw*hw,size_t size,dma_addr_t*dma){
	void*cpu=NULL;
	if(hw->test_ops&&hw->test_ops->dma_alloc){
		if(hw->test_ops->dma_alloc(hw->test_context,size,&cpu,dma))return NULL;
		return cpu;
	}
	return dma_alloc_coherent(hw->dev,size,dma);
}

void smmuv3_dma_free(smmuv3_hw*hw,size_t size,void*cpu,dma_addr_t dma){
	if(hw->test_ops&&hw->test_ops->dma_free){
		hw->test_ops->dma_free(hw->test_context,size,cpu,dma);
		return;
	}
	dma_free_coherent(hw->dev,size,cpu,dma);
}

void smmuv3_dma_sync(
	smmuv3_hw*hw,dma_addr_t dma,size_t size,dma_direction direction,
	bool for_cpu
){
	if(hw->test_ops&&hw->test_ops->dma_sync){
		hw->test_ops->dma_sync(
			hw->test_context,dma,size,direction,for_cpu
		);
		return;
	}
	if(for_cpu)dma_sync_single_for_cpu(hw->dev,dma,size,direction);
	else dma_sync_single_for_device(hw->dev,dma,size,direction);
}

int smmuv3_page1_layout(uint64_t size,bool broken,size_t*offset){
	if(unlikely(!offset))return EINVAL;
	if(size<SMMUV3_REG_SIZE)return ERANGE;
	if(broken){
		*offset=0;
		return 0;
	}
	if(size<0x10000U+SMMUV3_REG_SIZE)return ERANGE;
	*offset=0x10000U;
	return 0;
}

bool smmuv3_sid_bits_valid(unsigned bits){
	return bits>0U&&bits<=25U;
}

uint32_t smmuv3_cr1_config(void){
	return SMMUV3_CR1_TABLE_SH_ISH|SMMUV3_CR1_TABLE_OC_WB|
		SMMUV3_CR1_TABLE_IC_WB|SMMUV3_CR1_QUEUE_SH_ISH|
		SMMUV3_CR1_QUEUE_OC_WB|SMMUV3_CR1_QUEUE_IC_WB;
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

uint32_t smmuv3_queue_advance(const smmuv3_queue*queue,uint32_t pointer){
	return (pointer+1U)&smmuv3_queue_mask(queue);
}

bool smmuv3_queue_full(
	const smmuv3_queue*queue,uint32_t producer,uint32_t consumer
){
	return (producer^consumer)==smmuv3_queue_entries(queue);
}

bool smmuv3_queue_empty(uint32_t producer,uint32_t consumer){
	return producer==consumer;
}

bool smmuv3_queue_overflowed(uint32_t previous,uint32_t producer){
	return !!((previous^producer)&SMMUV3_Q_OVERFLOW);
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
	queue->base=smmuv3_dma_alloc(hw,queue->bytes,&queue->dma);
	if(!queue->base)return ENOMEM;
	if(queue->dma&((dma_addr_t)queue->bytes-1U)){
		smmuv3_dma_free(hw,queue->bytes,queue->base,queue->dma);
		memset(queue,0,sizeof(*queue));
		return EINVAL;
	}
	return 0;
}

void smmuv3_queue_free(smmuv3_hw*hw,smmuv3_queue*queue){
	if(queue->base)smmuv3_dma_free(hw,queue->bytes,queue->base,queue->dma);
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
	/* ERR keeps no meaning once CMDQ_ERR is inactive: it may still read as the last one. */
	gerror=smmuv3_read(hw,SMMUV3_GERROR);
	gerrorn=smmuv3_read(hw,SMMUV3_GERRORN);
	if(!((gerror^gerrorn)&SMMUV3_GERROR_CMDQ_ERR))return false;
	/* The SMMU has stopped, so CONS now names the command at fault. */
	raw_cons=smmuv3_read(hw,SMMUV3_CMDQ_CONS);
	error=(raw_cons&SMMUV3_CMDQ_CONS_ERR)>>24;
	entry=queue->base+(raw_cons&(smmuv3_queue_entries(queue)-1U))*queue->entry_dwords;
	if(error==SMMUV3_CMDQ_ERR_ABORT)dev_warn(hw->dev,"command queue fetch aborted; retrying");
	else if(error==SMMUV3_CMDQ_ERR_ATC_TIMEOUT)dev_warn(hw->dev,"command queue ATC invalidation timed out; retrying");
	else{
		smmuv3_dma_sync(
			hw,queue->dma+(dma_addr_t)(entry-queue->base)*sizeof(uint64_t),
			queue->entry_dwords*sizeof(uint64_t),DMA_BIDIRECTIONAL,true
		);
		dev_error(hw->dev,"command queue error %u at %#llx/%#llx; skipping",error,(unsigned long long)entry[0],(unsigned long long)entry[1]);
		entry[0]=smmuv3_sync_command();
		entry[1]=0;
		smmuv3_dma_sync(
			hw,queue->dma+(dma_addr_t)(entry-queue->base)*sizeof(uint64_t),
			queue->entry_dwords*sizeof(uint64_t),DMA_TO_DEVICE,false
		);
	}
	gerror=smmuv3_read(hw,SMMUV3_GERROR);
	gerrorn=smmuv3_read(hw,SMMUV3_GERRORN);
	active=(gerror^gerrorn)&SMMUV3_GERROR_ERR_MASK;
	if(active)smmuv3_write(hw,SMMUV3_GERRORN,gerror);
	return true;
}

/* How long a command may wait for room and for its sync: as Linux does with
 * ARM_SMMU_POLL_TIMEOUT_US, and far less for a caller that has IRQs off. */
#define SMMUV3_CMDQ_TIMEOUT_MS        1000U
#define SMMUV3_CMDQ_IRQS_OFF_TIMEOUT_MS 10U

/* Under cmd_lock: takes in what the SMMU has consumed since the last look.
 * False for a CONS that says nothing: all ones, as from a device that is gone,
 * or one that leaves more pending than the ring holds. */
static bool smmuv3_cmdq_update_locked(smmuv3_hw*hw){
	smmuv3_queue*queue=&hw->cmdq;
	uint32_t raw_cons=smmuv3_read(hw,SMMUV3_CMDQ_CONS);
	if(raw_cons!=UINT32_MAX&&smmuv3_cmdq_recover_locked(hw,raw_cons))
		raw_cons=smmuv3_read(hw,SMMUV3_CMDQ_CONS);
	/* Bit 31 is reserved: no CONS of a working SMMU is all ones. */
	if(raw_cons==UINT32_MAX)return false;
	uint32_t consumer=raw_cons&smmuv3_queue_mask(queue);
	if(((queue->producer-consumer)&smmuv3_queue_mask(queue))>smmuv3_queue_entries(queue))
		return false;
	queue->consumer=consumer;
	return true;
}

/* Queues a command once there is room. *position counts the commands queued up
 * to and with this one, so no wrap of the ring can bring it back. */
static int smmuv3_cmd_insert(smmuv3_hw*hw,uint64_t word0,uint64_t word1,
	uint64_t deadline,uint64_t*position){
	smmuv3_queue*queue=&hw->cmdq;
	uint32_t entries=smmuv3_queue_entries(queue);
	uint64_t*entry;
	for(;;){
		bool late=timer_read_tick()>=deadline;
		uintn_t flags=spinlock_lock_irqsave(&hw->cmd_lock);
		if(smmuv3_cmdq_update_locked(hw)&&
			!smmuv3_queue_full(queue,queue->producer,queue->consumer)){
			entry=queue->base+(queue->producer&(entries-1U))*queue->entry_dwords;
			entry[0]=word0;
			entry[1]=word1;
			smmuv3_dma_sync(
				hw,queue->dma+(dma_addr_t)(entry-queue->base)*sizeof(uint64_t),
				queue->entry_dwords*sizeof(uint64_t),DMA_TO_DEVICE,false
			);
			queue->producer=smmuv3_queue_advance(queue,queue->producer);
			*position=++hw->cmd_count;
			smmuv3_write(hw,SMMUV3_CMDQ_PROD,queue->producer);
			spinlock_unlock_irqrestore(&hw->cmd_lock,flags);
			return 0;
		}
		spinlock_unlock_irqrestore(&hw->cmd_lock,flags);
		if(late)return ETIMEDOUT;
		cpu_relax();
	}
}

/* Until the SMMU has consumed the command at position, whatever follows it. */
static int smmuv3_cmd_wait(smmuv3_hw*hw,uint64_t position,uint64_t deadline){
	smmuv3_queue*queue=&hw->cmdq;
	for(;;){
		bool late=timer_read_tick()>=deadline;
		uintn_t flags=spinlock_lock_irqsave(&hw->cmd_lock);
		bool valid=smmuv3_cmdq_update_locked(hw);
		uint32_t pending=(queue->producer-queue->consumer)&smmuv3_queue_mask(queue);
		/* cmd_count is never below position; pending can be above it. */
		bool done=valid&&pending<=hw->cmd_count-position;
		spinlock_unlock_irqrestore(&hw->cmd_lock,flags);
		if(done)return 0;
		if(late)return ETIMEDOUT;
		cpu_relax();
	}
}

int smmuv3_command(smmuv3_hw*hw,uint64_t word0,uint64_t word1,bool sync){
	/* The caller's IRQ state: it is what every wait below runs with. */
	uint64_t ms=irq_enabled()?SMMUV3_CMDQ_TIMEOUT_MS:SMMUV3_CMDQ_IRQS_OFF_TIMEOUT_MS;
	uint64_t deadline=timer_read_tick()+timer_read_freq()*ms/1000U;
	uint64_t position;
	int r;
	if((r=smmuv3_cmd_insert(hw,word0,word1,deadline,&position))!=0||!sync)return r;
	if((r=smmuv3_cmd_insert(hw,smmuv3_sync_command(),0,deadline,&position))!=0)return r;
	return smmuv3_cmd_wait(hw,position,deadline);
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
	if(!smmuv3_sid_bits_valid(hw->sid_bits))return E2BIG;
	hw->two_level=hw->two_level_supported&&hw->sid_bits>SMMUV3_STRTAB_SPLIT;
	if(hw->two_level){
		hw->l1_count=BIT(hw->sid_bits-SMMUV3_STRTAB_SPLIT);
		hw->stream_bytes=(size_t)hw->l1_count*sizeof(uint64_t);
		hw->stream_table=smmuv3_dma_alloc(hw,hw->stream_bytes,&hw->stream_dma);
		if(!hw->stream_table)return ENOMEM;
		if(hw->stream_dma&0x3fU){
			smmuv3_dma_free(hw,hw->stream_bytes,hw->stream_table,hw->stream_dma);
			hw->stream_table=NULL;
			return EINVAL;
		}
		hw->l2_tables=zalloc((size_t)hw->l1_count*sizeof(*hw->l2_tables));
		if(!hw->l2_tables){
			smmuv3_dma_free(hw,hw->stream_bytes,hw->stream_table,hw->stream_dma);
			hw->stream_table=NULL;
			return ENOMEM;
		}
		memset(hw->stream_table,0,hw->stream_bytes);
	}else{
		unsigned entries=BIT(hw->sid_bits);
		if((size_t)entries>SIZE_MAX/SMMUV3_STE_SIZE)return EOVERFLOW;
		hw->stream_bytes=(size_t)BIT(hw->sid_bits)*SMMUV3_STE_SIZE;
		hw->stream_table=smmuv3_dma_alloc(hw,hw->stream_bytes,&hw->stream_dma);
		if(!hw->stream_table)return ENOMEM;
		if(hw->stream_dma&0x3fU){
			smmuv3_dma_free(hw,hw->stream_bytes,hw->stream_table,hw->stream_dma);
			hw->stream_table=NULL;
			return EINVAL;
		}
		smmuv3_init_abort_stes(hw->stream_table,entries);
	}
	smmuv3_dma_sync(hw,hw->stream_dma,hw->stream_bytes,DMA_TO_DEVICE,false);
	return 0;
}

void smmuv3_free_stream_table(smmuv3_hw*hw){
	if(hw->l2_tables)for(unsigned index=0;index<hw->l1_count;index++){
		smmuv3_l2*l2=hw->l2_tables[index];
		if(!l2)continue;
		smmuv3_dma_free(hw,(size_t)SMMUV3_L2_ENTRIES*SMMUV3_STE_SIZE,l2->stes,l2->dma);
		free(l2);
	}
	free(hw->l2_tables);
	hw->l2_tables=NULL;
	if(hw->stream_table)smmuv3_dma_free(hw,hw->stream_bytes,hw->stream_table,hw->stream_dma);
	hw->stream_table=NULL;
	hw->stream_bytes=0;
	hw->l1_count=0;
}
