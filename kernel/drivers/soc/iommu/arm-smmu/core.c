#define TAG "arm-smmu"
#include"arm-smmu.h"

unsigned smmu_size_bits(unsigned value){
	static const uint8_t bits[]={32,36,40,42,44,48,52};
	return value<ARRAY_SIZE(bits)?bits[value]:48U;
}

unsigned smmu_limit_iova_bits(unsigned bits,bool three_level){
	return MIN(bits,three_level?39U:48U);
}

uint32_t smmu_fault_status(uint32_t fsr){
	return fsr&SMMU_FSR_FAULT;
}

int smmu_check(arm_smmu_hw*hw,uint32_t offset,size_t bytes){
	if(unlikely(!hw||!hw->base||offset>hw->size||bytes>hw->size-offset))return ERANGE;
	return 0;
}

uint32_t smmu_read(arm_smmu_hw*hw,uint32_t offset){
	return mmio_read32(hw->base+offset);
}

void smmu_write(arm_smmu_hw*hw,uint32_t offset,uint32_t value){
	mmio_write32(hw->base+offset,value);
}

static uint32_t smmu_gr1_base(arm_smmu_hw*hw){
	return BIT(hw->pgshift);
}

uint32_t smmu_context_base(arm_smmu_hw*hw,unsigned context){
	return (uint32_t)((hw->numpage+context)<<hw->pgshift);
}

static void smmu_writeq(arm_smmu_hw*hw,uint32_t offset,uint64_t value){
	mmio_write64(hw->base+offset,value);
}

void smmu_write_bypass(arm_smmu_hw*hw,unsigned index){
	uint32_t value=SMMU_S2CR_TYPE_BYPASS|SMMU_S2CR_SHCFG_NSH;
	if(hw->qcom_bypass_quirk)value=hw->bypass_context_bank|SMMU_S2CR_SHCFG_NSH;
	smmu_write(hw,SMMU_GR0_S2CR(index),value);
}

static void smmu_mmu500_reset(arm_smmu_hw*hw){
	uint32_t acr,major;
	if(!hw->profile->mmu500)return;
	major=(smmu_read(hw,SMMU_GR0_ID7)>>4)&0xfU;
	acr=smmu_read(hw,SMMU_GR0_ACR);
	if(major>=2U)acr&=~SMMU_MMU500_ACR_CACHE_LOCK;
	acr|=SMMU_MMU500_ACR_SMTNMB_TLBEN|SMMU_MMU500_ACR_S2CRB_TLBEN;
	smmu_write(hw,SMMU_GR0_ACR,acr);
}

static bool smmu_is_adreno(arm_smmu_hw*hw){
	fdt tree;
	if(unlikely(!hw||!hw->dev))return false;
	if(of_is_compatible(&hw->dev->of,"qcom,adreno-smmu"))return true;
	tree=of_node_get_fdt(&hw->dev->of);
	return tree&&
		fdt_getprop(tree,hw->dev->of.node,"qcom,dynamic",NULL)&&
		fdt_getprop(tree,hw->dev->of.node,"attach-impl-defs",NULL);
}

int smmu_qcom_configure_bypass(arm_smmu_hw*hw){
	uint32_t index,value,gr1,cb;
	if(!hw->profile->qcom||!hw->stream_match||smmu_is_adreno(hw))return 0;
	index=MIN(hw->num_mapping_groups,128U)-1U;
	smmu_write(hw,SMMU_GR0_S2CR(index),SMMU_S2CR_TYPE_BYPASS|SMMU_S2CR_SHCFG_NSH|SMMU_S2CR_CBNDX_MASK);
	value=smmu_read(hw,SMMU_GR0_S2CR(index));
	if((value&SMMU_S2CR_TYPE_MASK)==SMMU_S2CR_TYPE_BYPASS)return 0;
	if(hw->num_context_banks-hw->num_s2_context_banks<2U)return ENOSPC;
	hw->qcom_bypass_quirk=true;
	hw->bypass_context_bank=(uint8_t)(hw->num_context_banks-1U);
	if(hw->num_mapping_groups>128U)hw->num_mapping_groups=128U;
	gr1=smmu_gr1_base(hw);
	cb=smmu_context_base(hw,hw->bypass_context_bank);
	if(smmu_check(hw,cb+SMMU_CB_SCTLR,sizeof(uint32_t))!=0||smmu_check(hw,gr1+SMMU_GR1_CBAR(hw->bypass_context_bank),sizeof(uint32_t))!=0)return ERANGE;
	smmu_write(hw,cb+SMMU_CB_SCTLR,0);
	smmu_write(hw,gr1+SMMU_GR1_CBAR(hw->bypass_context_bank),SMMU_CBAR_TYPE_S1_TRANS_S2_BYPASS);
	dev_warn(hw->dev,"firmware S2CR bypass quirk enabled on context bank %u",hw->bypass_context_bank);
	return 0;
}

int smmu_apply_impl_reset(arm_smmu_hw*hw){
	int r;
	smmu_mmu500_reset(hw);
	if(!hw->profile->sdm845)return 0;
	r=qcom_scm_qsmmu500_wait_safe_toggle(false);
	if(r==EPROBE_DEFER)return r;
	if(r){
		dev_error(hw->dev,"failed to disable MMU-500 wait-for-safe: %s",strerror(r));
		return r;
	}
	dev_verbose(hw->dev,"MMU-500 wait-for-safe disabled");
	return 0;
}

static int smmu_tlb_sync(arm_smmu_hw*hw,uint32_t sync,uint32_t status){
	smmu_write(hw,sync,0);
	for(unsigned timeout=0;timeout<1000000U;timeout++){
		if(!(smmu_read(hw,status)&SMMU_TLB_ACTIVE))return 0;
		cpu_relax();
	}
	return ETIMEDOUT;
}

int smmu_global_flush(arm_smmu_hw*hw){
	smmu_write(hw,SMMU_GR0_TLBIALLH,0);
	smmu_write(hw,SMMU_GR0_TLBIALLNSNH,0);
	return smmu_tlb_sync(hw,SMMU_GR0_TLBGSYNC,SMMU_GR0_TLBGSTATUS);
}

static int smmu_context_flush(arm_smmu_domain*domain){
	arm_smmu_hw*hw=domain->hw;
	uint32_t base=smmu_context_base(hw,domain->context_bank);
	if(!domain->attach_refs)return 0;
	smmu_write(hw,base+SMMU_CB_TLBIASID,domain->asid);
	return smmu_tlb_sync(hw,base+SMMU_CB_TLBSYNC,base+SMMU_CB_TLBSTATUS);
}

void smmu_flush_all(iommu_domain*core){
	arm_smmu_domain*domain=core?core->private:NULL;
	if(domain&&!domain->core.dma_direct)(void)smmu_context_flush(domain);
}

int smmu_lock(arm_smmu_hw*hw){
	int r;
	do{
		r=mutex_lock(&hw->lock);
	}while(r==EINTR);
	return r;
}

static bool smmu_consumer_dma_direct(device*consumer){
	fdt tree;
	if(unlikely(!consumer||(tree=of_node_get_fdt(&consumer->of))==NULL))return false;
	return of_is_compatible(&consumer->of,"qcom,sde-kms")||
		fdt_getprop(tree,consumer->of.node,"qcom,smmu-s1-bypass",NULL)!=NULL;
}

static bool smmu_consumer_private_domain(device*consumer){
	if(unlikely(!consumer))return false;
	return of_is_compatible(&consumer->of,"qcom,ipa-smmu-ap-cb")||
		of_is_compatible(&consumer->of,"qcom,ipa-smmu-wlan-cb")||
		of_is_compatible(&consumer->of,"qcom,ipa-smmu-uc-cb");
}

static int smmu_allocate_context(arm_smmu_hw*hw,unsigned*out){
	unsigned context;
	if(unlikely(!hw||!out))return EINVAL;
	for(context=hw->num_s2_context_banks;context<hw->num_context_banks;context++){
		uint32_t base;
		if(hw->context_owned[context])continue;
		base=smmu_context_base(hw,context);
		if(hw->skip_init&&(smmu_read(hw,base+SMMU_CB_SCTLR)&SMMU_SCTLR_M))continue;
		hw->context_owned[context]=true;
		*out=context;
		return 0;
	}
	return ENOSPC;
}

iommu_domain*smmu_domain_alloc(iommu_provider*provider,device*consumer){
	arm_smmu_hw*hw=provider?provider->private:NULL;
	arm_smmu_domain*domain;
	unsigned context_bank,iova_bits;
	bool direct,shared;
	int r;
	if(unlikely(!hw))EPRET(EINVAL);
	if(unlikely((r=smmu_lock(hw))!=0))EPRET(r);
	direct=smmu_consumer_dma_direct(consumer);
	shared=!direct&&!smmu_consumer_private_domain(consumer);
	if(shared&&(domain=hw->shared_domain)){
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
	domain->core.private=domain;
	domain->core.aperture_start=0;
	domain->core.aperture_end=UINT64_MAX;
	domain->core.dma_direct=direct;
	domain->shared=shared;
	if((r=smmu_allocate_context(hw,&context_bank))!=0){
		free(domain);
		mutex_unlock(&hw->lock);
		EPRET(r);
	}
	domain->context_bank=(uint8_t)context_bank;
	domain->owns_context=true;
	domain->asid=(uint16_t)(domain->context_bank+1U);
	iova_bits=hw->iova_bits;
	if((r=arm_lpae_pgtable_init(&domain->table,hw->dev,iova_bits,hw->pa_mask))!=0){
		hw->context_owned[domain->context_bank]=false;
		free(domain);
		mutex_unlock(&hw->lock);
		EPRET(r);
	}
	if(!direct){
		domain->core.aperture_end=BIT(iova_bits)-1U;
		if(shared)hw->shared_domain=domain;
	}
	mutex_unlock(&hw->lock);
	return &domain->core;
}

void smmu_domain_free(iommu_domain*core){
	arm_smmu_domain*domain=core?core->private:NULL;
	arm_smmu_hw*hw;
	int r;
	if(!domain||(hw=domain->hw)==NULL)return;
	if(unlikely((r=smmu_lock(hw))!=0))return;
	if(domain->allocation_refs>1){
		domain->allocation_refs--;
		mutex_unlock(&hw->lock);
		return;
	}
	if(domain->attach_refs){
		mutex_unlock(&hw->lock);
		return;
	}
	if(domain->owns_context)hw->context_owned[domain->context_bank]=false;
	if(hw->shared_domain==domain)hw->shared_domain=NULL;
	mutex_unlock(&hw->lock);
	arm_lpae_pgtable_destroy(&domain->table);
	free(domain);
}

bool smmu_context_mode_valid(uint32_t cbar,uint32_t sctlr,bool direct){
	if((cbar&SMMU_CBAR_TYPE_MASK)!=SMMU_CBAR_TYPE_S1_TRANS_S2_BYPASS)return false;
	return !!(sctlr&SMMU_SCTLR_M)!=direct;
}

int smmu_program_context(arm_smmu_domain*domain){
	arm_smmu_hw*hw=domain->hw;
	uint32_t gr1=smmu_gr1_base(hw);
	uint32_t cb=smmu_context_base(hw,domain->context_bank);
	uint32_t actual_cbar,actual_sctlr,sctlr,tcr;
	uint64_t ttbr;
	if(domain->context_bank>=hw->num_context_banks)return ENOSPC;
	if(!domain->table.root)return EINVAL;
	if(smmu_check(hw,cb+SMMU_CB_TLBSTATUS,sizeof(uint32_t))!=0)return ERANGE;
	smmu_write(hw,cb+SMMU_CB_SCTLR,0);
	if(hw->profile->version==ARM_SMMU_V2){
		smmu_write(hw,gr1+SMMU_GR1_CBA2R(domain->context_bank),SMMU_CBA2R_VA64);
		tcr=(64U-domain->table.iova_bits)|SMMU_TCR_EPD1|(1U<<8)|(1U<<10)|(3U<<12);
		smmu_write(hw,cb+SMMU_CB_TCR2,SMMU_TCR2_SEP_UPSTREAM|SMMU_TCR2_AS|hw->oas_encoding);
	}else tcr=SMMU_TCR_EAE|SMMU_TCR_EPD1|(1U<<8)|(1U<<10)|(3U<<12);
	smmu_write(hw,gr1+SMMU_GR1_CBAR(domain->context_bank),SMMU_CBAR_TYPE_S1_TRANS_S2_BYPASS|SMMU_CBAR_S1_MEMATTR_WB|SMMU_CBAR_S1_BPSHCFG_NSH);
	if(hw->profile->qcom&&!hw->profile->mmu500)smmu_write(hw,cb+SMMU_CB_ACTLR,SMMU_QCOM_ACTLR_SHAREABLE);
	smmu_write(hw,cb+SMMU_CB_TCR,tcr);
	ttbr=(domain->table.root->dma&ARM_LPAE_ADDR_MASK)|((uint64_t)domain->asid<<48);
	smmu_writeq(hw,cb+SMMU_CB_TTBR0,ttbr);
	smmu_writeq(hw,cb+SMMU_CB_TTBR1,0);
	smmu_write(hw,cb+SMMU_CB_CONTEXTIDR,domain->asid);
	smmu_write(hw,cb+SMMU_CB_MAIR0,(uint32_t)SMMU_MAIR);
	smmu_write(hw,cb+SMMU_CB_MAIR1,(uint32_t)(SMMU_MAIR>>32));
	smmu_write(hw,cb+SMMU_CB_FSR,UINT32_MAX);
	sctlr=SMMU_SCTLR_S1_ASIDPNE|SMMU_SCTLR_CFCFG|SMMU_SCTLR_CFIE|SMMU_SCTLR_CFRE|SMMU_SCTLR_SHCFG_NSH|SMMU_SCTLR_AFE|SMMU_SCTLR_TRE;
	if(!domain->core.dma_direct)sctlr|=SMMU_SCTLR_M;
	smmu_write(hw,cb+SMMU_CB_SCTLR,sctlr);
	actual_cbar=smmu_read(hw,gr1+SMMU_GR1_CBAR(domain->context_bank));
	actual_sctlr=smmu_read(hw,cb+SMMU_CB_SCTLR);
	/* Qualcomm MMU-500 implementations may treat advisory cache, shareability and fault-control fields as RAZ/WI. */
	if(!smmu_context_mode_valid(actual_cbar,actual_sctlr,domain->core.dma_direct)){
		dev_error(
			hw->dev,"context %u essential register readback failed in %s mode: CBAR %#x SCTLR %#x",
			domain->context_bank,domain->core.dma_direct?"stage-1-bypass":"translated",actual_cbar,actual_sctlr
		);
		return EIO;
	}
	if(domain->core.dma_direct){
		dev_verbose(hw->dev,"stage-1 bypass context %u programmed with complete translation registers",domain->context_bank);
		return smmu_global_flush(hw);
	}
	return smmu_context_flush(domain);
}

static bool smmu_streams_overlap(uint16_t first_id,uint16_t first_mask,uint16_t second_id,uint16_t second_mask){
	return !((first_id^second_id)&~(first_mask|second_mask));
}

static int smmu_find_stream(arm_smmu_hw*hw,uint16_t sid,uint16_t mask){
	int free_slot=-ENOSPC;
	if(!hw->stream_match)return sid<hw->num_mapping_groups?(int)sid:-ERANGE;
	for(unsigned index=0;index<hw->num_mapping_groups;index++){
		arm_smmu_stream*stream=&hw->streams[index];
		if(!stream->valid){
			if(free_slot<0)free_slot=(int)index;
			continue;
		}
		if((mask&stream->mask)==mask&&!((sid^stream->id)&~stream->mask))return (int)index;
		if(smmu_streams_overlap(stream->id,stream->mask,sid,mask))return -EINVAL;
	}
	return free_slot;
}

int smmu_find_handoff_context(
	arm_smmu_hw*hw,const iommu_fwspec*specs,unsigned count
){
	int context=-ENOENT;
	if(unlikely(!hw||!specs||!count||!hw->skip_init||!hw->streams))return -ENOENT;
	for(unsigned index=0;index<count;index++){
		const iommu_fwspec*spec=&specs[index];
		uint32_t raw_mask=spec->args_count>1?spec->args[1]:0;
		uint16_t sid,mask;
		int slot;
		arm_smmu_stream*stream;
		if(
			!spec->args_count||spec->args_count>2U||
			spec->args[0]&~hw->streamid_mask||raw_mask&~hw->smr_mask_mask
		)return -EINVAL;
		sid=(uint16_t)spec->args[0];
		mask=(uint16_t)raw_mask;
		if(!hw->stream_match&&mask)return -EINVAL;
		sid&=(uint16_t)~mask;
		slot=smmu_find_stream(hw,sid,mask);
		if(slot<0)continue;
		stream=&hw->streams[slot];
		if(!stream->valid||!stream->firmware)continue;
		if(context<0)context=stream->context_bank;
		else if(context!=(int)stream->context_bank)return -EBUSY;
	}
	return context;
}

unsigned smmu_preserve_firmware_streams(arm_smmu_hw*hw){
	unsigned preserved=0;
	if(unlikely(!hw||!hw->skip_init||!hw->streams))return 0;
	for(unsigned index=0;index<hw->num_mapping_groups;index++){
		arm_smmu_stream*stream=&hw->streams[index];
		uint32_t smr=smmu_read(hw,SMMU_GR0_SMR(index));
		uint32_t s2cr=smmu_read(hw,SMMU_GR0_S2CR(index));
		bool valid=hw->extended_ids?(s2cr&SMMU_S2CR_EXIDVALID)!=0:(smr&SMMU_SMR_VALID)!=0;
		if(!valid)continue;
		stream->id=(uint16_t)(smr&hw->streamid_mask);
		stream->mask=(uint16_t)((smr>>16)&hw->smr_mask_mask);
		stream->saved_s2cr=s2cr;
		stream->valid=true;
		stream->firmware=true;
		stream->context_bank=(uint8_t)(s2cr&SMMU_S2CR_CBNDX_MASK);
		if(!(s2cr&SMMU_S2CR_TYPE_MASK)&&stream->context_bank<hw->num_context_banks)
			hw->context_owned[stream->context_bank]=true;
		preserved++;
	}
	return preserved;
}

static bool smmu_stream_programmed(arm_smmu_hw*hw,unsigned index,uint16_t sid,uint16_t mask,uint32_t s2cr){
	uint32_t actual,expected,compare;
	actual=smmu_read(hw,SMMU_GR0_S2CR(index));
	compare=SMMU_S2CR_TYPE_MASK|SMMU_S2CR_SHCFG_NSH|SMMU_S2CR_EXIDVALID|SMMU_S2CR_CBNDX_MASK;
	if((actual&compare)!=(s2cr&compare))return false;
	if(!hw->stream_match)return true;
	actual=smmu_read(hw,SMMU_GR0_SMR(index));
	expected=((uint32_t)mask<<16)|sid;
	compare=(hw->smr_mask_mask<<16)|hw->streamid_mask;
	if(!hw->extended_ids)expected|=SMMU_SMR_VALID,compare|=SMMU_SMR_VALID;
	return (actual&compare)==expected;
}

int smmu_get_stream(arm_smmu_domain*domain,const iommu_fwspec*spec,unsigned*slot){
	arm_smmu_hw*hw=domain->hw;
	arm_smmu_stream*stream;
	uint32_t raw_mask;
	uint16_t sid,mask;
	uint32_t smr,s2cr;
	int index;
	if(unlikely(!spec||!slot||!spec->args_count||spec->args_count>2U))return EINVAL;
	raw_mask=spec->args_count>1?spec->args[1]:0;
	if(spec->args[0]&~hw->streamid_mask)return ERANGE;
	if(raw_mask&~hw->smr_mask_mask)return ERANGE;
	sid=(uint16_t)spec->args[0];
	mask=(uint16_t)raw_mask;
	if(!hw->stream_match&&mask)return EINVAL;
	sid&=(uint16_t)~mask;
	if((index=smmu_find_stream(hw,sid,mask))<0)return -index;
	stream=&hw->streams[index];
	if(stream->valid){
		if(unlikely(stream->refs==UINT_MAX))return EOVERFLOW;
		if(stream->firmware&&!stream->refs){
			if(stream->id!=sid||stream->mask!=mask)return EBUSY;
			s2cr=domain->context_bank|SMMU_S2CR_SHCFG_NSH;
			if(hw->extended_ids)s2cr|=SMMU_S2CR_EXIDVALID;
			smmu_write(hw,SMMU_GR0_S2CR((unsigned)index),s2cr);
			if(!smmu_stream_programmed(hw,(unsigned)index,sid,mask,s2cr)){
				smmu_write(hw,SMMU_GR0_S2CR((unsigned)index),stream->saved_s2cr);
				return EIO;
			}
			stream->direct=domain->core.dma_direct;
			stream->context_bank=domain->context_bank;
		}else if(stream->direct!=domain->core.dma_direct||stream->context_bank!=domain->context_bank)return EBUSY;
		stream->refs++;
		*slot=(unsigned)index;
		return 0;
	}
	s2cr=domain->context_bank|SMMU_S2CR_SHCFG_NSH;
	if(hw->extended_ids)s2cr|=SMMU_S2CR_EXIDVALID;
	if(hw->stream_match){
		smr=((uint32_t)mask<<16)|sid;
		if(!hw->extended_ids)smr|=SMMU_SMR_VALID;
		smmu_write(hw,SMMU_GR0_S2CR((unsigned)index),s2cr);
		smmu_write(hw,SMMU_GR0_SMR((unsigned)index),smr);
	}else smmu_write(hw,SMMU_GR0_S2CR((unsigned)index),s2cr);
	if(!smmu_stream_programmed(hw,(unsigned)index,sid,mask,s2cr)){
		smmu_write_bypass(hw,(unsigned)index);
		if(hw->stream_match)smmu_write(hw,SMMU_GR0_SMR((unsigned)index),0);
		return EIO;
	}
	*stream=(arm_smmu_stream){
		.id=sid,
		.mask=mask,
		.refs=1,
		.valid=true,
		.direct=domain->core.dma_direct,
		.context_bank=domain->context_bank,
	};
	*slot=(unsigned)index;
	return 0;
}

void smmu_put_stream(arm_smmu_hw*hw,unsigned slot){
	arm_smmu_stream*stream;
	if(unlikely(!hw||slot>=hw->num_mapping_groups))return;
	stream=&hw->streams[slot];
	if(unlikely(!stream->valid||!stream->refs))return;
	if(--stream->refs)return;
	if(stream->firmware){
		smmu_write(hw,SMMU_GR0_S2CR(slot),stream->saved_s2cr);
		stream->direct=false;
		stream->context_bank=(uint8_t)(stream->saved_s2cr&SMMU_S2CR_CBNDX_MASK);
		return;
	}
	smmu_write_bypass(hw,slot);
	if(hw->stream_match)smmu_write(hw,SMMU_GR0_SMR(slot),0);
	*stream=(arm_smmu_stream){0};
}
