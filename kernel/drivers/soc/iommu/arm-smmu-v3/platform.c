#define TAG "arm-smmu-v3-platform"
#include"arm-smmu-v3.h"

int smmuv3_irq_layout(
	fdt tree,int node,unsigned indices[2],unsigned*count,bool*combined
){
	static const char*const names[]={
		"combined","eventq","gerror","cmdq-sync","priq",
	};
	bool present[ARRAY_SIZE(names)]={0};
	int names_count;
	if(unlikely(!tree||node<0||!indices||!count||!combined))return EINVAL;
	names_count=fdt_stringlist_count(tree,node,"interrupt-names");
	if(names_count==-FDT_ERR_NOTFOUND)return ENOENT;
	if(names_count<=0||names_count>4)return EINVAL;
	for(int index=0;index<names_count;index++){
		const char*name=fdt_stringlist_get(
			tree,node,"interrupt-names",index,NULL
		);
		int name_index;
		if(!name)return EINVAL;
		for(name_index=0;name_index<(int)ARRAY_SIZE(names);name_index++)
			if(!strcmp(name,names[name_index]))break;
		if(name_index==(int)ARRAY_SIZE(names)||present[name_index])return EINVAL;
		present[name_index]=true;
	}
	if(present[0]){
		if(names_count!=1)return EINVAL;
		indices[0]=0;
		*count=1;
		*combined=true;
		return 0;
	}
	if(!present[1]||!present[2])return EINVAL;
	indices[0]=(unsigned)fdt_stringlist_search(tree,node,"interrupt-names","eventq");
	indices[1]=(unsigned)fdt_stringlist_search(tree,node,"interrupt-names","gerror");
	*count=2;
	*combined=false;
	return 0;
}

static int smmuv3_hw_init(smmuv3_hw*hw){
	uint32_t idr0,idr1,idr5,cr0,cr1,strcfg,stall_model,ttendian;
	uint64_t qbase;
	unsigned cmd_log,evt_log,pa_bits;
	int r;
	idr0=smmuv3_read(hw,SMMUV3_IDR0);
	if(!(idr0&SMMUV3_IDR0_S1P)||!(idr0&SMMUV3_IDR0_TTF_AARCH64))return ENOTSUP;
	ttendian=idr0&SMMUV3_IDR0_TTENDIAN;
	if(ttendian!=SMMUV3_IDR0_TTENDIAN_MIXED&&ttendian!=SMMUV3_IDR0_TTENDIAN_LE)return ENOTSUP;
	hw->two_level_supported=(idr0&SMMUV3_IDR0_ST_LVL)==SMMUV3_IDR0_ST_LVL_2;
	hw->hyp=!!(idr0&SMMUV3_IDR0_HYP);
	stall_model=idr0&SMMUV3_IDR0_STALL_MODEL;
	hw->stalls=stall_model==SMMUV3_IDR0_STALL_MODEL_STALL||stall_model==SMMUV3_IDR0_STALL_MODEL_FORCE;
	hw->stall_force=stall_model==SMMUV3_IDR0_STALL_MODEL_FORCE;
	idr1=smmuv3_read(hw,SMMUV3_IDR1);
	if(idr1&(SMMUV3_IDR1_TABLES_PRESET|SMMUV3_IDR1_QUEUES_PRESET|SMMUV3_IDR1_REL))return ENOTSUP;
	hw->sid_bits=(uint8_t)(idr1&SMMUV3_IDR1_SIDSIZE);
	if(!smmuv3_sid_bits_valid(hw->sid_bits))return E2BIG;
	cmd_log=(idr1&SMMUV3_IDR1_CMDQS)>>21;
	evt_log=(idr1&SMMUV3_IDR1_EVTQS)>>16;
	idr5=smmuv3_read(hw,SMMUV3_IDR5);
	if(!(idr5&SMMUV3_IDR5_GRAN4K))return ENOTSUP;
	hw->oas_encoding=(uint8_t)(idr5&SMMUV3_IDR5_OAS);
	if(hw->oas_encoding>6U)return ENOTSUP;
	pa_bits=hw->oas_encoding==0?32U:hw->oas_encoding==1?36U:
		hw->oas_encoding==2?40U:hw->oas_encoding==3?42U:
		hw->oas_encoding==4?44U:hw->oas_encoding==5?48U:52U;
	pa_bits=MIN(pa_bits,48U);
	hw->oas_encoding=(uint8_t)MIN(hw->oas_encoding,5U);
	hw->pa_mask=BIT(pa_bits)-1U;
	cr0=smmuv3_read(hw,SMMUV3_CR0);
	if((cr0&SMMUV3_CR0_SMMUEN)&&(r=smmuv3_update_gbpa(hw,SMMUV3_GBPA_ABORT,0))!=0)return r;
	if((r=smmuv3_write_sync(hw,SMMUV3_IRQ_CTRL,SMMUV3_IRQ_CTRLACK,0))!=0)return r;
	if((r=smmuv3_write_sync(hw,SMMUV3_CR0,SMMUV3_CR0ACK,0))!=0)return r;
	if((r=smmuv3_alloc_stream_table(hw))!=0)return r;
	if((r=smmuv3_queue_alloc(hw,&hw->cmdq,cmd_log,SMMUV3_CMDQ_ENT_DWORDS))!=0)return r;
	if((r=smmuv3_queue_alloc(hw,&hw->evtq,evt_log,SMMUV3_EVTQ_ENT_DWORDS))!=0)return r;
	cr1=smmuv3_cr1_config();
	smmuv3_write(hw,SMMUV3_CR1,cr1);
	smmuv3_write(hw,SMMUV3_CR2,SMMUV3_CR2_PTM|SMMUV3_CR2_RECINVSID);
	smmuv3_writeq(hw,SMMUV3_STRTAB_BASE,(hw->stream_dma&SMMUV3_STRTAB_ADDR_MASK)|SMMUV3_STRTAB_BASE_RA);
	strcfg=hw->sid_bits;
	if(hw->two_level)strcfg|=SMMUV3_STRTAB_CFG_2LVL|SMMUV3_STRTAB_CFG_SPLIT;
	smmuv3_write(hw,SMMUV3_STRTAB_BASE_CFG,strcfg);
	qbase=SMMUV3_Q_BASE_RWA|(hw->cmdq.dma&SMMUV3_Q_BASE_ADDR_MASK)|hw->cmdq.log2_entries;
	smmuv3_writeq(hw,SMMUV3_CMDQ_BASE,qbase);
	smmuv3_write(hw,SMMUV3_CMDQ_PROD,0);
	smmuv3_write(hw,SMMUV3_CMDQ_CONS,0);
	if((r=smmuv3_write_sync(hw,SMMUV3_CR0,SMMUV3_CR0ACK,SMMUV3_CR0_CMDQEN))!=0)return r;
	if((r=smmuv3_command(hw,SMMUV3_CMDQ_OP_CFGI_ALL,31U,true))!=0)return r;
	if(hw->hyp&&(r=smmuv3_command(hw,SMMUV3_CMDQ_OP_TLBI_EL2_ALL,0,true))!=0)return r;
	if((r=smmuv3_command(hw,SMMUV3_CMDQ_OP_TLBI_NSNH_ALL,0,true))!=0)return r;
	qbase=SMMUV3_Q_BASE_RWA|(hw->evtq.dma&SMMUV3_Q_BASE_ADDR_MASK)|hw->evtq.log2_entries;
	smmuv3_writeq(hw,SMMUV3_EVTQ_BASE,qbase);
	smmuv3_page1_write(hw,SMMUV3_EVTQ_PROD,0);
	smmuv3_page1_write(hw,SMMUV3_EVTQ_CONS,0);
	if((r=smmuv3_setup_irqs(hw))!=0)return r;
	smmuv3_write(hw,SMMUV3_IRQ_CTRL,SMMUV3_IRQ_EVTQ|SMMUV3_IRQ_GERROR);
	if((r=smmuv3_write_sync(hw,SMMUV3_IRQ_CTRL,SMMUV3_IRQ_CTRLACK,SMMUV3_IRQ_EVTQ|SMMUV3_IRQ_GERROR))!=0)return r;
	return smmuv3_write_sync(hw,SMMUV3_CR0,SMMUV3_CR0ACK,SMMUV3_CR0_CMDQEN|SMMUV3_CR0_EVTQEN|SMMUV3_CR0_SMMUEN);
}

static void smmuv3_hw_release(smmuv3_hw*hw){
	smmuv3_queue_free(hw,&hw->evtq);
	smmuv3_queue_free(hw,&hw->cmdq);
	smmuv3_free_stream_table(hw);
}

int smmuv3_hw_disable(smmuv3_hw*hw){
	int abort_r=0,irq_r,cr0_r;
	if(!hw||!hw->base||!hw->page1)return 0;
	/* Stop queue DMA before freeing queue or stream-table allocations; always attempt CR0 after IRQ control. */
	if(smmuv3_read(hw,SMMUV3_CR0)&SMMUV3_CR0_SMMUEN)
		abort_r=smmuv3_update_gbpa(hw,SMMUV3_GBPA_ABORT,0);
	if(abort_r)return abort_r;
	irq_r=smmuv3_write_sync(hw,SMMUV3_IRQ_CTRL,SMMUV3_IRQ_CTRLACK,0);
	cr0_r=smmuv3_write_sync(hw,SMMUV3_CR0,SMMUV3_CR0ACK,0);
	if(irq_r)return irq_r;
	return cr0_r;
}

static void smmuv3_release_resources(smmuv3_hw*hw){
	smmuv3_release_irqs(hw);
	smmuv3_hw_release(hw);
	smmuv3_release_clocks(hw);
	hw->base=NULL;
	hw->page1=NULL;
	hw->size=0;
}

static int smmuv3_probe(device*dev){
	smmuv3_hw*hw;
	uint32_t cells=0;
	bool broken_page1;
	int r;
	if(unlikely(!dev||(hw=dev->data)==NULL||!dev->res||dev->res->length>SIZE_MAX))return EINVAL;
	memzero(hw,sizeof(*hw));
	hw->dev=dev;
	hw->base=(uint8_t*)(uintptr_t)dev->res->base;
	hw->size=(size_t)dev->res->length;
	broken_page1=of_count_u8(&dev->of,"cavium,cn9900-broken-page1-regspace")>=0;
	if((r=smmuv3_page1_layout(hw->size,broken_page1,&hw->page1_offset))!=0)return r;
	hw->page1=hw->base+hw->page1_offset;
	mutex_init(&hw->lock,"arm-smmu-v3");
	spinlock_init(&hw->cmd_lock);
	spinlock_init(&hw->evt_lock);
	if((r=smmuv3_prepare_clocks(hw))!=0)return r;
	if((r=smmuv3_hw_init(hw))!=0)goto fail;
	if(of_read_u32(&dev->of,"#iommu-cells",&cells)!=0||cells!=1U){
		r=EINVAL;
		goto fail;
	}
	hw->provider=(iommu_provider){
		.dev=dev,
		.ops=&smmuv3_ops,
		.iommu_cells=1,
		.private=hw,
	};
	if((r=iommu_provider_register(&hw->provider))!=0)goto fail;
	dev_info(dev,"ARM SMMUv3: %u-bit SID, %s stream table",hw->sid_bits,hw->two_level?"two-level":"linear");
	return 0;
fail:
	{
		int cleanup=smmuv3_hw_disable(hw);
		/* Retain live queue memory after a failed stop so remove can retry safely. */
		if(cleanup&&(hw->stream_table||hw->cmdq.base||hw->evtq.base))return cleanup;
		smmuv3_release_resources(hw);
	}
	return r;
}

static int smmuv3_remove(device*dev){
	smmuv3_hw*hw;
	int r;
	if(unlikely(!dev||!(hw=dev->data)))return EINVAL;
	if(hw->provider.registered&&(r=iommu_provider_unregister(&hw->provider))!=0)return r;
	if(hw->shared_domain)return EBUSY;
	if((r=smmuv3_hw_disable(hw))!=0)return r;
	smmuv3_release_resources(hw);
	return 0;
}

static const of_match smmuv3_of_match[]={
	{"arm,smmu-v3",NULL},
	{NULL,NULL},
};

static driver smmuv3_driver={
	.id="arm-smmu-v3",
	.name="ARM SMMUv3",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(smmuv3_hw),
	.of=(of_match*)smmuv3_of_match,
	.probe=smmuv3_probe,
	.remove=smmuv3_remove,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(smmuv3_driver);
