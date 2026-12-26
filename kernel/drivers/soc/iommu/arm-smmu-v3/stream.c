#define TAG "arm-smmu-v3-stream"
#include"arm-smmu-v3.h"

static uint64_t*smmuv3_get_ste(smmuv3_hw*hw,uint32_t sid,bool create){
	smmuv3_l2*l2;
	unsigned l1,l2_index;
	if(sid>=BIT(hw->sid_bits))return NULL;
	if(!hw->two_level)return hw->stream_table+(size_t)sid*SMMUV3_STE_DWORDS;
	l1=sid>>SMMUV3_STRTAB_SPLIT;
	l2_index=sid&(SMMUV3_L2_ENTRIES-1U);
	if(!(l2=hw->l2_tables[l1])){
		uint64_t descriptor;
		if(!create)return NULL;
		if(!(l2=zalloc(sizeof(*l2))))return NULL;
		l2->stes=smmuv3_dma_alloc(
			hw,(size_t)SMMUV3_L2_ENTRIES*SMMUV3_STE_SIZE,&l2->dma
		);
		if(!l2->stes){
			free(l2);
			return NULL;
		}
		smmuv3_init_abort_stes(l2->stes,SMMUV3_L2_ENTRIES);
		smmuv3_dma_sync(
			hw,l2->dma,(size_t)SMMUV3_L2_ENTRIES*SMMUV3_STE_SIZE,
			DMA_TO_DEVICE,false
		);
		hw->l2_tables[l1]=l2;
		descriptor=(l2->dma&SMMUV3_L1_ADDR_MASK)|SMMUV3_L1_SPAN;
		hw->stream_table[l1]=descriptor;
		smmuv3_dma_sync(
			hw,hw->stream_dma+(dma_addr_t)l1*sizeof(uint64_t),
			sizeof(uint64_t),DMA_TO_DEVICE,false
		);
	}
	return l2->stes+(size_t)l2_index*SMMUV3_STE_DWORDS;
}

uint64_t*smmuv3_test_get_ste(smmuv3_hw*hw,uint32_t sid){
	return hw?smmuv3_get_ste(hw,sid,true):NULL;
}

static dma_addr_t smmuv3_ste_dma(smmuv3_hw*hw,uint32_t sid,uint64_t*ste){
	if(!hw->two_level)return hw->stream_dma+(dma_addr_t)(ste-hw->stream_table)*8U;
	return hw->l2_tables[sid>>SMMUV3_STRTAB_SPLIT]->dma+(dma_addr_t)(sid&(SMMUV3_L2_ENTRIES-1U))*SMMUV3_STE_SIZE;
}

static smmuv3_stream*smmuv3_find_stream(smmuv3_hw*hw,uint32_t sid){
	smmuv3_stream*stream;
	for(stream=hw->streams;stream;stream=stream->next)
		if(stream->sid==sid)return stream;
	return NULL;
}

static int smmuv3_set_stream(smmuv3_domain*domain,uint32_t sid){
	smmuv3_hw*hw=domain->hw;
	smmuv3_stream*stream;
	uint64_t*ste,first,second;
	dma_addr_t dma;
	int r;
	if(sid>=BIT(hw->sid_bits))return ERANGE;
	if((stream=smmuv3_find_stream(hw,sid))){
		if(stream->refs==UINT_MAX)return EOVERFLOW;
		stream->refs++;
		return 0;
	}
	if(!(ste=smmuv3_get_ste(hw,sid,true)))return ENOMEM;
	if((ste[0]&SMMUV3_STE_VALID)&&(ste[0]&SMMUV3_STE_CFG_MASK)!=SMMUV3_STE_CFG_ABORT)return EBUSY;
	if(unlikely(!(stream=zalloc(sizeof(*stream)))))return ENOMEM;
	first=SMMUV3_STE_VALID|SMMUV3_STE_CFG_S1|(domain->context_dma&SMMUV3_STE_S1CTXPTR_MASK);
	second=SMMUV3_STE_S1DSS_SSID0|SMMUV3_STE_S1CIR_WBRA|SMMUV3_STE_S1COR_WBRA|SMMUV3_STE_S1CSH_ISH;
	if(hw->stalls&&!hw->stall_force)second|=SMMUV3_STE_S1STALLD;
	if(ste[0]&SMMUV3_STE_VALID){
		ste[0]=0;
		dma=smmuv3_ste_dma(hw,sid,ste);
		smmuv3_dma_sync(hw,dma,sizeof(uint64_t),DMA_TO_DEVICE,false);
		if((r=smmuv3_cfgi_ste(hw,sid))!=0){
			ste[0]=SMMUV3_STE_VALID|SMMUV3_STE_CFG_ABORT;
			smmuv3_dma_sync(hw,dma,sizeof(uint64_t),DMA_TO_DEVICE,false);
			(void)smmuv3_cfgi_ste(hw,sid);
			free(stream);
			return r;
		}
	}
	for(unsigned index=1;index<SMMUV3_STE_DWORDS;index++)ste[index]=0;
	ste[1]=second;
	ste[0]=first;
	dma=smmuv3_ste_dma(hw,sid,ste);
	smmuv3_dma_sync(hw,dma,SMMUV3_STE_SIZE,DMA_TO_DEVICE,false);
	if((r=smmuv3_cfgi_ste(hw,sid))!=0){
		memset(ste,0,SMMUV3_STE_SIZE);
		ste[0]=SMMUV3_STE_VALID|SMMUV3_STE_CFG_ABORT;
		smmuv3_dma_sync(hw,dma,SMMUV3_STE_SIZE,DMA_TO_DEVICE,false);
		(void)smmuv3_cfgi_ste(hw,sid);
		free(stream);
		return r;
	}
	stream->sid=sid;
	stream->refs=1;
	stream->next=hw->streams;
	hw->streams=stream;
	return 0;
}

int smmuv3_test_set_stream(smmuv3_domain*domain,uint32_t sid){
	return domain?smmuv3_set_stream(domain,sid):EINVAL;
}

static int smmuv3_abort_stream(smmuv3_hw*hw,uint32_t sid,uint64_t*ste){
	dma_addr_t dma=smmuv3_ste_dma(hw,sid,ste);
	int r;
	ste[0]=0;
	smmuv3_dma_sync(hw,dma,sizeof(uint64_t),DMA_TO_DEVICE,false);
	if((r=smmuv3_cfgi_ste(hw,sid))!=0){
		ste[0]=SMMUV3_STE_VALID|SMMUV3_STE_CFG_ABORT;
		smmuv3_dma_sync(hw,dma,sizeof(uint64_t),DMA_TO_DEVICE,false);
		return r;
	}
	memset(ste,0,SMMUV3_STE_SIZE);
	ste[0]=SMMUV3_STE_VALID|SMMUV3_STE_CFG_ABORT;
	smmuv3_dma_sync(hw,dma,SMMUV3_STE_SIZE,DMA_TO_DEVICE,false);
	return smmuv3_cfgi_ste(hw,sid);
}

static int smmuv3_put_stream(smmuv3_hw*hw,uint32_t sid){
	smmuv3_stream**at=&hw->streams,*stream;
	uint64_t*ste;
	int r=0;
	while((stream=*at)&&stream->sid!=sid)at=&stream->next;
	if(!stream)return ENOENT;
	if(stream->refs>1){
		stream->refs--;
		return 0;
	}
	ste=smmuv3_get_ste(hw,sid,false);
	if(ste)r=smmuv3_abort_stream(hw,sid,ste);
	else r=EFAULT;
	if(r)return r;
	*at=stream->next;
	free(stream);
	return 0;
}

int smmuv3_test_put_stream(smmuv3_hw*hw,uint32_t sid){
	return hw?smmuv3_put_stream(hw,sid):EINVAL;
}

static int smmuv3_program_context(smmuv3_domain*domain){
	smmuv3_hw*hw=domain->hw;
	uint64_t word0;
	unsigned t0sz=64U-domain->table.iova_bits;
	memset(domain->context,0,ARM_LPAE_PAGE_SIZE);
	word0=t0sz|(1ULL<<8)|(1ULL<<10)|(3ULL<<12)|SMMUV3_CD_EPD1|SMMUV3_CD_VALID|((uint64_t)hw->oas_encoding<<32)|
		SMMUV3_CD_AA64|SMMUV3_CD_R|SMMUV3_CD_A|SMMUV3_CD_ASET|((uint64_t)domain->asid<<48);
	domain->context[0]=word0;
	domain->context[1]=domain->table.root->dma&SMMUV3_CD_TTB0_MASK;
	domain->context[3]=SMMUV3_MAIR;
	smmuv3_dma_sync(
		hw,domain->context_dma,ARM_LPAE_PAGE_SIZE,DMA_TO_DEVICE,false
	);
	return 0;
}

static iommu_domain*smmuv3_domain_alloc(iommu_provider*provider,device*consumer,const iommu_fwspec*specs,unsigned int count){
	smmuv3_hw*hw=provider?provider->private:NULL;
	smmuv3_domain*domain;
	int r;
	(void)consumer;
	(void)specs;(void)count;
	if(unlikely(!hw))EPRET(EINVAL);
	if(unlikely((r=smmuv3_lock(hw))!=0))EPRET(r);
	if((domain=hw->shared_domain)){
		domain->allocation_refs++;
		mutex_unlock(&hw->lock);
		return &domain->core;
	}
	if(unlikely(!(domain=zalloc(sizeof(*domain))))){
		mutex_unlock(&hw->lock);
		EPRET(ENOMEM);
	}
	domain->hw=hw;
	domain->allocation_refs=1;
	domain->asid=1;
	if((r=arm_lpae_pgtable_init(&domain->table,hw->dev,48U,hw->pa_mask))!=0)goto fail;
	domain->context=smmuv3_dma_alloc(hw,ARM_LPAE_PAGE_SIZE,&domain->context_dma);
	if(!domain->context){
		r=ENOMEM;
		goto fail_table;
	}
	domain->core.private=domain;
	domain->core.aperture_start=0;
	domain->core.aperture_end=BIT(48)-1U;
	hw->shared_domain=domain;
	mutex_unlock(&hw->lock);
	return &domain->core;
fail_table:
	arm_lpae_pgtable_destroy(&domain->table);
fail:
	free(domain);
	mutex_unlock(&hw->lock);
	EPRET(r);
}

static void smmuv3_domain_free(iommu_domain*core){
	smmuv3_domain*domain=core?core->private:NULL;
	smmuv3_hw*hw;
	int r;
	if(!domain||(hw=domain->hw)==NULL)return;
	if(unlikely((r=smmuv3_lock(hw))!=0))return;
	if(domain->allocation_refs>1){
		domain->allocation_refs--;
		mutex_unlock(&hw->lock);
		return;
	}
	if(domain->attach_refs||domain->unmap_done){
		mutex_unlock(&hw->lock);
		return;
	}
	hw->shared_domain=NULL;
	mutex_unlock(&hw->lock);
	smmuv3_dma_free(hw,ARM_LPAE_PAGE_SIZE,domain->context,domain->context_dma);
	arm_lpae_pgtable_destroy(&domain->table);
	free(domain);
}

static int smmuv3_attach(iommu_domain*core,device*consumer,const iommu_fwspec*specs,unsigned count){
	smmuv3_domain*domain=core?core->private:NULL;
	smmuv3_attachment*attachment,*existing;
	smmuv3_hw*hw;
	unsigned processed=0,retained=0;
	bool context_started=false;
	int r=0;
	if(unlikely(!domain||(hw=domain->hw)==NULL||!consumer||!specs||!count))return EINVAL;
	if((size_t)count>SIZE_MAX/sizeof(*attachment->sids))return EOVERFLOW;
	if(unlikely(!(attachment=zalloc(sizeof(*attachment)))))return ENOMEM;
	attachment->sids=zalloc((size_t)count*sizeof(*attachment->sids));
	if(unlikely(!attachment->sids)){
		free(attachment);
		return ENOMEM;
	}
	attachment->consumer=consumer;
	attachment->count=count;
	for(unsigned index=0;index<count;index++){
		if(specs[index].args_count!=1U||specs[index].args[0]>=BIT(hw->sid_bits)){
			r=specs[index].args_count!=1U?EINVAL:ERANGE;
			goto fail_alloc;
		}
		attachment->sids[index]=specs[index].args[0];
	}
	if(unlikely((r=smmuv3_lock(hw))!=0))goto fail_alloc;
	if(hw->shared_domain!=domain){
		r=EINVAL;
		goto out;
	}
	if(domain->unmap_done){
		r=EBUSY;
		goto out;
	}
	for(existing=hw->attachments;existing;existing=existing->next)
		if(existing->consumer==consumer){
			r=EEXIST;
			goto out;
		}
	if(!domain->attach_refs){
		if((r=smmuv3_program_context(domain))!=0)goto out;
		context_started=true;
	}
	for(;processed<count;processed++)
		if((r=smmuv3_set_stream(domain,attachment->sids[processed]))!=0)goto out;
	attachment->next=hw->attachments;
	hw->attachments=attachment;
	domain->attach_refs++;
out:
	if(r)while(processed){
		uint32_t sid=attachment->sids[--processed];
		int cleanup=smmuv3_put_stream(hw,sid);
		if(cleanup){
			dev_error(hw->dev,"failed to roll back SID %#x: %s",sid,strerror(cleanup));
			attachment->sids[retained++]=sid;
		}
	}
	if(r&&context_started&&!domain->attach_refs){
		memset(domain->context,0,ARM_LPAE_PAGE_SIZE);
		smmuv3_dma_sync(
			hw,domain->context_dma,ARM_LPAE_PAGE_SIZE,DMA_TO_DEVICE,false
		);
	}
	if(r&&retained){
		attachment->count=retained;
		attachment->next=hw->attachments;
		hw->attachments=attachment;
		domain->attach_refs++;
	}
	mutex_unlock(&hw->lock);
	if(!r||retained)return r;
fail_alloc:
	free(attachment->sids);
	free(attachment);
	return r;
}

static int smmuv3_detach(iommu_domain*core,device*consumer){
	smmuv3_domain*domain=core?core->private:NULL;
	smmuv3_attachment**at,*attachment;
	smmuv3_hw*hw;
	unsigned retained=0;
	int first_error=0,r;
	if(!domain||(hw=domain->hw)==NULL||!consumer)return EINVAL;
	if(unlikely((r=smmuv3_lock(hw))!=0))return r;
	if(domain->unmap_done){
		mutex_unlock(&hw->lock);
		return EBUSY;
	}
	for(at=&hw->attachments;(attachment=*at)&&attachment->consumer!=consumer;at=&attachment->next);
	if(!attachment){
		mutex_unlock(&hw->lock);
		return ENOENT;
	}
	for(unsigned index=0;index<attachment->count;index++){
		uint32_t sid=attachment->sids[index];
		r=smmuv3_put_stream(hw,sid);
		if(r){
			dev_error(hw->dev,"failed to detach SID %#x: %s",sid,strerror(r));
			attachment->sids[retained++]=sid;
			if(!first_error)first_error=r;
		}
	}
	if(retained){
		attachment->count=retained;
		mutex_unlock(&hw->lock);
		return first_error;
	}
	*at=attachment->next;
	if(domain->attach_refs)domain->attach_refs--;
	mutex_unlock(&hw->lock);
	free(attachment->sids);
	free(attachment);
	return 0;
}

static int smmuv3_map(iommu_domain*core,uint64_t iova,uint64_t paddr,size_t size,unsigned prot){
	smmuv3_domain*domain=core?core->private:NULL;
	smmuv3_hw*hw;
	int r;
	if(!domain||(hw=domain->hw)==NULL)return EINVAL;
	if(unlikely((r=smmuv3_lock(hw))!=0))return r;
	if(domain->unmap_done)r=EBUSY;
	else r=arm_lpae_map(&domain->table,iova,paddr,size,prot);
	mutex_unlock(&hw->lock);
	return r;
}

static size_t smmuv3_unmap(iommu_domain*core,uint64_t iova,size_t size){
	smmuv3_domain*domain=core?core->private:NULL;
	smmuv3_hw*hw;
	uint64_t start=iova;
	size_t done=0,retained=0,requested=size;
	bool original_retry=false;
	int r;
	if(!domain||(hw=domain->hw)==NULL||!size)return 0;
	if(unlikely((r=smmuv3_lock(hw))!=0))return 0;
	if(domain->unmap_done){
		start=domain->unmap_iova;
		requested=domain->unmap_size;
		retained=domain->unmap_done;
		original_retry=iova==start&&size==requested;
		if(!original_retry&&(iova<start||iova-start!=retained||
			requested<retained||size!=requested-retained))
			goto out;
	}
	if(retained){
		/* Retired ranges must reach the TLB before further progress. */
		if(smmuv3_flush_domain(domain))goto out;
		domain->unmap_iova=0;
		domain->unmap_size=0;
		domain->unmap_done=0;
		if(original_retry){
			done=retained;
			if(done==requested)goto complete;
			iova=start+done;
			size=requested-done;
		}
	}
	{
		size_t progress=arm_lpae_unmap(&domain->table,iova,size);
		if(!progress)goto complete;
		done+=progress;
		if(smmuv3_unmap_pending_begin(
			domain,original_retry?start:iova,
			original_retry?requested:size,done
		))goto out;
	}
	if(smmuv3_flush_domain(domain))done=0;
	else done=smmuv3_unmap_pending_finish(domain,0);
complete:
	mutex_unlock(&hw->lock);
	return done;
out:
	mutex_unlock(&hw->lock);
	return 0;
}

int smmuv3_unmap_pending_begin(
	smmuv3_domain*domain,uint64_t iova,size_t size,size_t done
){
	if(unlikely(!domain||!size||!done||done>size))return EINVAL;
	if(domain->unmap_done){
		if(domain->unmap_iova!=iova||domain->unmap_size!=size||
			domain->unmap_done!=done)return EBUSY;
		return 0;
	}
	domain->unmap_iova=iova;
	domain->unmap_size=size;
	domain->unmap_done=done;
	return 0;
}

size_t smmuv3_unmap_pending_finish(smmuv3_domain*domain,int flush_error){
	size_t done;
	if(!domain||!domain->unmap_done||flush_error)return 0;
	done=domain->unmap_done;
	domain->unmap_iova=0;
	domain->unmap_size=0;
	domain->unmap_done=0;
	return done;
}

static uint64_t smmuv3_iova_to_phys(iommu_domain*core,uint64_t iova){
	smmuv3_domain*domain=core?core->private:NULL;
	if(domain)return arm_lpae_iova_to_phys(&domain->table,iova);
	return UINT64_MAX;
}

static int smmuv3_mapping_matches(iommu_domain*core,uint64_t iova,uint64_t paddr,size_t size,unsigned prot){
	smmuv3_domain*domain=core?core->private:NULL;
	if(!domain)return EINVAL;
	return arm_lpae_mapping_matches(&domain->table,iova,paddr,size,prot);
}

static size_t smmuv3_unmapped_span(iommu_domain*core,uint64_t iova,size_t max_size){
	smmuv3_domain*domain=core?core->private:NULL;
	if(domain)return arm_lpae_unmapped_span(&domain->table,iova,max_size);
	return 0;
}

const iommu_ops smmuv3_ops={
	.domain_alloc=smmuv3_domain_alloc,
	.domain_free=smmuv3_domain_free,
	.attach_dev=smmuv3_attach,
	.detach_dev=smmuv3_detach,
	.map=smmuv3_map,
	.unmap=smmuv3_unmap,
	.iova_to_phys=smmuv3_iova_to_phys,
	.mapping_matches=smmuv3_mapping_matches,
	.unmapped_span=smmuv3_unmapped_span,
	.flush_all=smmuv3_flush_all,
};

bool smmuv3_irq(unsigned irq,void*arg){
	smmuv3_hw*hw=arg;
	smmuv3_queue*queue;
	uint32_t producer,mask,gerror,gerrorn,active,raw_cons;
	uintn_t flags;
	bool handled=false;
	(void)irq;
	if(!hw)return false;
	gerror=smmuv3_read(hw,SMMUV3_GERROR);
	gerrorn=smmuv3_read(hw,SMMUV3_GERRORN);
	active=(gerror^gerrorn)&SMMUV3_GERROR_ERR_MASK;
	if(active){
		bool recovered=false,busy=false;
		dev_error(hw->dev,"global error %#x",active);
		handled=true;
		if(active&SMMUV3_GERROR_CMDQ_ERR){
			if(spinlock_trylock(&hw->cmd_lock)==0){
				raw_cons=smmuv3_read(hw,SMMUV3_CMDQ_CONS);
				recovered=smmuv3_cmdq_recover_locked(hw,raw_cons);
				spinlock_unlock(&hw->cmd_lock);
			}else busy=true;
		}
		/* Who has the queue recovers it at its next look at CONS, and only an
		 * active CMDQ_ERR tells it to: that acknowledges the other errors too. */
		if(!recovered&&!busy)smmuv3_write(hw,SMMUV3_GERRORN,gerror);
		if(active&SMMUV3_GERROR_SFM_ERR){
			dev_error(hw->dev,"SMMU entered service failure mode");
			smmuv3_write(hw,SMMUV3_IRQ_CTRL,0);
			smmuv3_write(hw,SMMUV3_CR0,0);
			return true;
		}
	}
	queue=&hw->evtq;
	if(!queue->base||!hw->page1)return handled;
	flags=spinlock_lock_irqsave(&hw->evt_lock);
	mask=smmuv3_queue_mask(queue);
	producer=smmuv3_page1_read(hw,SMMUV3_EVTQ_PROD)&(mask|SMMUV3_Q_OVERFLOW);
	if(smmuv3_queue_overflowed(queue->producer,producer)){
		dev_error(hw->dev,"event queue overflow; events were lost");
		handled=true;
	}
	queue->producer=producer;
	while((queue->consumer&mask)!=(producer&mask)){
		uint64_t*event=queue->base+(queue->consumer&(smmuv3_queue_entries(queue)-1U))*queue->entry_dwords;
		smmuv3_dma_sync(
			hw,queue->dma+(dma_addr_t)(event-queue->base)*sizeof(uint64_t),
			queue->entry_dwords*sizeof(uint64_t),DMA_FROM_DEVICE,true
		);
		dev_error(
			hw->dev,"event %#llx sid %#llx address %#llx",
			(unsigned long long)(event[0]&0xffU),
			(unsigned long long)(event[0]>>32),
			(unsigned long long)event[2]
		);
		if(event[1]&BIT(31)){
			uint64_t resume=SMMUV3_CMDQ_OP_RESUME|SMMUV3_CMDQ_RESUME_ABORT|(event[0]&0xffffffff00000000ULL);
			int r=smmuv3_command(hw,resume,event[1]&0xffffU,false);
			if(r)dev_error(hw->dev,"failed to terminate stalled SID %#llx: %s",(unsigned long long)(event[0]>>32),strerror(r));
		}
		queue->consumer=(queue->consumer&SMMUV3_Q_OVERFLOW)|
			smmuv3_queue_advance(queue,queue->consumer&mask);
		handled=true;
	}
	queue->consumer=(queue->consumer&~SMMUV3_Q_OVERFLOW)|(producer&SMMUV3_Q_OVERFLOW);
	smmuv3_page1_write(hw,SMMUV3_EVTQ_CONS,queue->consumer);
	spinlock_unlock_irqrestore(&hw->evt_lock,flags);
	return handled;
}

void smmuv3_release_irqs(smmuv3_hw*hw){
	while(hw->irq_count){
		unsigned irq=hw->irqs[--hw->irq_count];
		irq_disable(irq);
		(void)irq_unregister_handler(irq,smmuv3_irq,hw);
	}
}

int smmuv3_setup_irqs(smmuv3_hw*hw){
	irq_type type;
	unsigned indices[2],count=0;
	bool combined=false;
	fdt tree=device_get_fdt(hw->dev);
	int r;
	if(tree&&(r=smmuv3_irq_layout(
		tree,hw->dev->of.node,indices,&count,&combined
	))==0){
		(void)combined;
	}else if(tree&&r!=ENOENT)return r;
	else{
		indices[0]=0;
		count=1;
		if((r=of_irq_get(&hw->dev->of,0,&hw->irqs[0],&type))!=0)return r;
		if((r=of_irq_get(&hw->dev->of,1,&hw->irqs[1],&type))==0){
			indices[1]=1;
			count=2;
		}else if(r!=ENOENT)return r;
	}
	for(unsigned index=0;index<count;index++){
		r=of_irq_get(
			&hw->dev->of,(int)indices[index],&hw->irqs[index],&type
		);
		if(r)return r;
		if((r=irq_register(hw->irqs[index],smmuv3_irq,hw,"arm-smmu-v3"))!=0)return r;
		hw->irq_count++;
		if((r=irq_set_type(hw->irqs[index],type))!=0)return r;
		irq_enable(hw->irqs[index]);
	}
	return 0;
}

void smmuv3_release_clocks(smmuv3_hw*hw){
	while(hw->clock_count){
		clk*clock=hw->clocks[--hw->clock_count];
		clk_disable_unprepare(clock);
		clk_put(clock);
	}
	free(hw->clocks);
	hw->clocks=NULL;
}

int smmuv3_prepare_clocks(smmuv3_hw*hw){
	int count,r;
	count=of_count_phandle_with_args(&hw->dev->of,"clocks","#clock-cells");
	if(count<0){
		if(count==-ENOENT)return 0;
		return -count;
	}
	if(!count)return 0;
	if(unlikely(!(hw->clocks=zalloc((size_t)count*sizeof(*hw->clocks)))))return ENOMEM;
	for(int index=0;index<count;index++){
		clk*clock=clk_get_index(hw->dev,(unsigned)index);
		if(!clock){
			r=errno;
			if(!r)r=EPROBE_DEFER;
			goto fail;
		}
		hw->clocks[hw->clock_count++]=clock;
		if((r=clk_prepare_enable(clock))!=0)goto fail;
	}
	return 0;
fail:
	smmuv3_release_clocks(hw);
	return r;
}
