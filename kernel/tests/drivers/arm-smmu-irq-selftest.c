#define TAG "arm-smmu-irq-test"
#include"../../drivers/soc/iommu/arm-smmu/arm-smmu.h"
#include<kernel/core/of.h>
#include<kernel/tests/selftest.h>

typedef struct smmu_irq_fixture{
	uint8_t storage[4096];
	uint8_t registers[0x10000];
	arm_smmu_stream streams[2];
	fdt tree;
	device dev;
	arm_smmu_hw hw;
	irq_chip chip;
	irq_domain*domain;
	unsigned rejected;
	unsigned writes,epd_enter,epd_program,epd_clear;
	unsigned old_tlbi,old_sync,new_tlbi,new_sync;
	unsigned transition_ttbr,sctlr_final,sctlr_clear,sctlr_restore;
	bool transition_translating,old_tlbi_translating,old_tlbi_epd,resume_after_epd;
	uint16_t old_tlbi_asid,new_tlbi_asid;
	uint32_t clear_tcr;
	uint32_t epd_sctlr,sctlr_program_value,sctlr_restore_value;
	uint64_t transition_root;
}smmu_irq_fixture;

static int smmu_irq_translate(irq_domain*domain,const irq_fwspec*spec,uint64_t*hwirq,irq_type*type){
	(void)domain;
	if(spec->param_count!=2)return EINVAL;
	*hwirq=spec->param[0];
	*type=spec->param[1];
	return 0;
}

static int smmu_irq_set_type(irq_data*data,irq_type type){
	smmu_irq_fixture*fixture=data->chip_data;
	if(type==IRQ_TYPE_LEVEL_HIGH)return 0;
	fixture->rejected++;
	return ENOTSUP;
}

static bool smmu_irq_foreign(unsigned irq,void*arg){
	(void)irq;
	(void)arg;
	return true;
}

static const irq_domain_ops smmu_irq_domain_ops={.translate=smmu_irq_translate};
static const arm_smmu_profile smmu_irq_profile_v2={
	.version=ARM_SMMU_V2,.s2cr_shcfg=true,
};

static void smmu_irq_register_write(smmu_irq_fixture*fixture,uint32_t offset,
	uint64_t value,size_t size){
	uint32_t cb=smmu_context_base(&fixture->hw,1U),old,sctlr,tcr;
	unsigned sequence;
	bool inject_stall_fault=false;
	if(offset>sizeof(fixture->registers)||size>sizeof(fixture->registers)-offset)return;
	sequence=++fixture->writes;
	if(offset==cb+SMMU_CB_SCTLR){
		memcpy(&old,fixture->registers+offset,sizeof(old));
		if(!value&&(old&SMMU_SCTLR_M))fixture->sctlr_clear++;
		if(fixture->epd_program&&!fixture->sctlr_final&&(value&SMMU_SCTLR_M)){
			fixture->sctlr_final=sequence;
			fixture->sctlr_program_value=(uint32_t)value;
		}
		if(fixture->epd_clear&&!fixture->sctlr_restore&&(value&SMMU_SCTLR_M)&&
		   (value&SMMU_SCTLR_CFCFG)){
			fixture->sctlr_restore=sequence;
			fixture->sctlr_restore_value=(uint32_t)value;
		}
	}
	if(offset==cb+SMMU_CB_TCR){
		if((value&(SMMU_TCR_EPD0|SMMU_TCR_EPD1))==(SMMU_TCR_EPD0|SMMU_TCR_EPD1)){
			if(!fixture->epd_enter){
				memcpy(&old,fixture->registers+cb+SMMU_CB_SCTLR,sizeof(old));
				fixture->epd_enter=sequence;
				fixture->epd_sctlr=old;
				fixture->transition_translating=!!(old&SMMU_SCTLR_M);
				inject_stall_fault=true;
			}else if(!fixture->epd_program)fixture->epd_program=sequence;
		}else if(fixture->epd_program&&!fixture->epd_clear&&!(value&SMMU_TCR_EPD0)){
			fixture->epd_clear=sequence;
			fixture->clear_tcr=(uint32_t)value;
		}
	}
	if(offset==cb+SMMU_CB_TTBR0&&fixture->epd_enter&&!fixture->transition_ttbr){
		fixture->transition_ttbr=sequence;
		fixture->transition_root=value;
	}
	if(offset==cb+SMMU_CB_TLBIASID){
		if(!fixture->old_tlbi){
			memcpy(&sctlr,fixture->registers+cb+SMMU_CB_SCTLR,sizeof(sctlr));
			memcpy(&tcr,fixture->registers+cb+SMMU_CB_TCR,sizeof(tcr));
			fixture->old_tlbi=sequence;
			fixture->old_tlbi_asid=(uint16_t)value;
			fixture->old_tlbi_translating=!!(sctlr&SMMU_SCTLR_M);
			fixture->old_tlbi_epd=(tcr&(SMMU_TCR_EPD0|SMMU_TCR_EPD1))==
				(SMMU_TCR_EPD0|SMMU_TCR_EPD1);
		}else if(!fixture->new_tlbi){
			fixture->new_tlbi=sequence;
			fixture->new_tlbi_asid=(uint16_t)value;
		}
	}
	if(offset==cb+SMMU_CB_TLBSYNC){
		if(fixture->old_tlbi&&!fixture->old_sync)fixture->old_sync=sequence;
		else if(fixture->new_tlbi&&!fixture->new_sync)fixture->new_sync=sequence;
	}
	if(offset==cb+SMMU_CB_RESUME&&fixture->epd_enter)fixture->resume_after_epd=true;
	memcpy(fixture->registers+offset,&value,size);
	if(inject_stall_fault){
		uint32_t fsr=SMMU_FSR_SS|SMMU_FSR_TF;
		memcpy(fixture->registers+cb+SMMU_CB_FSR,&fsr,sizeof(fsr));
	}
}

static uint32_t smmu_irq_mmio_read(void*data,uint32_t offset){
	smmu_irq_fixture*fixture=data;
	uint32_t value=UINT32_MAX;
	if(offset<=sizeof(fixture->registers)-sizeof(value))
		memcpy(&value,fixture->registers+offset,sizeof(value));
	return value;
}

static void smmu_irq_mmio_write(void*data,uint32_t offset,uint64_t value,size_t size){
	smmu_irq_register_write(data,offset,value,size);
}

static const struct smmu_test_mmio smmu_irq_mmio={
	.read=smmu_irq_mmio_read,.write=smmu_irq_mmio_write,
};

static int smmu_irq_fixture_init(smmu_irq_fixture*fixture,unsigned contexts,
	int global,const unsigned*numbers,unsigned count){
	fdt32_t interrupts[16];
	int controller,node,r=0;
	if(count>ARRAY_SIZE(interrupts)/2U)return E2BIG;
	memzero(fixture,sizeof(*fixture));
	fixture->tree=fixture->storage;
	if(fdt_create_empty_tree(fixture->tree,sizeof(fixture->storage)))return EINVAL;
	controller=fdt_add_subnode(fixture->tree,0,"interrupt-controller");
	if(controller<0||fdt_setprop_u32(fixture->tree,controller,"phandle",1)||
	   fdt_setprop_u32(fixture->tree,controller,"#interrupt-cells",2)||
	   fdt_setprop(fixture->tree,controller,"interrupt-controller",NULL,0))return EINVAL;
	node=fdt_add_subnode(fixture->tree,0,"iommu");
	if(node<0||fdt_setprop_u32(fixture->tree,node,"interrupt-parent",1))return EINVAL;
	if(global>=0&&fdt_setprop_u32(fixture->tree,node,"#global-interrupts",(uint32_t)global))return EINVAL;
	for(unsigned i=0;i<count;i++){
		interrupts[i*2U]=cpu_to_fdt32(numbers[i]);
		interrupts[i*2U+1U]=cpu_to_fdt32(IRQ_TYPE_LEVEL_HIGH);
	}
	if(count&&fdt_setprop(fixture->tree,node,"interrupts",interrupts,count*2U*sizeof(*interrupts)))return EINVAL;
	controller=of_path_offset(fixture->tree,"/interrupt-controller");
	if(controller<0)return EINVAL;
	fixture->chip=(irq_chip){.name="smmu-irq-model",.set_type=smmu_irq_set_type};
	fixture->domain=irq_domain_create("smmu-irq-model",fixture->tree,controller,32,
		&fixture->chip,&smmu_irq_domain_ops,fixture,NULL,0);
	if(!fixture->domain)return errno?:ENOMEM;
	strlcpy(fixture->dev.id,"smmu-irq-test",sizeof(fixture->dev.id));
	fixture->dev.of=(of_node){.fdt=&fixture->tree,.node=node};
	fixture->hw.dev=&fixture->dev;
	fixture->hw.num_context_banks=contexts;
	mutex_init(&fixture->hw.lock,"arm-smmu-irq-test");
	smmu_fault_init(&fixture->hw);
	if(!fixture->hw.fault_queue)r=ENOMEM;
	return r;
}

static void smmu_irq_fixture_cleanup(smmu_irq_fixture*fixture){
	if(fixture->hw.fault_queue)smmu_release_irqs(&fixture->hw);
	if(fixture->domain){
		irq_domain_dispose_mappings(fixture->domain);
		irq_domain_remove(fixture->domain);
	}
	free(fixture);
}

static int smmu_irq_fail(const char*message){
	log_error("SMMU IRQ ownership: %s",message);
	return EIO;
}

static int smmu_irq_boundary_case(void){
	static const unsigned numbers[]={1,2,3};
	smmu_irq_fixture*fixture=zalloc(sizeof(*fixture));
	int error,r=EIO;
	if(!fixture)return ENOMEM;
	if(smmu_irq_fixture_init(fixture,2U,1,numbers,ARRAY_SIZE(numbers)))goto out;
	error=smmu_setup_irqs(&fixture->hw);
	if(error||fixture->hw.irq_count!=1U||fixture->rejected){
		log_error("SMMU IRQ boundary setup error %d count %u rejected %u",
			error,fixture->hw.irq_count,fixture->rejected);
		r=smmu_irq_fail("reject the global/context boundary");
		goto out;
	}
	if(smmu_request_context_irq(&fixture->hw,1U)||fixture->hw.irq_count!=2U){
		r=smmu_irq_fail("request the last context IRQ");
		goto out;
	}
	if(smmu_request_context_irq(&fixture->hw,1U)||fixture->hw.irq_count!=2U){
		r=smmu_irq_fail("make an owned context request idempotent");
		goto out;
	}
	if(smmu_request_context_irq(&fixture->hw,0U)||fixture->hw.irq_count!=3U){
		r=smmu_irq_fail("request a distinct context IRQ");
		goto out;
	}
	if(smmu_request_context_irq(&fixture->hw,2U)!=EINVAL){
		r=smmu_irq_fail("reject an out-of-range context");
		goto out;
	}
	r=0;
out:
	smmu_irq_fixture_cleanup(fixture);
	return r;
}

static int smmu_irq_zero_case(void){
	static const unsigned numbers[]={1,2,3};
	smmu_irq_fixture*fixture=zalloc(sizeof(*fixture));
	int error,r=EIO;
	if(!fixture)return ENOMEM;
	if(smmu_irq_fixture_init(fixture,2U,0,numbers,ARRAY_SIZE(numbers)))goto out;
	error=smmu_setup_irqs(&fixture->hw);
	if(error||fixture->hw.irq_count!=0U||fixture->hw.irq_dt_count!=3U||
	   !fixture->hw.context_irqs||fixture->hw.context_irq_base!=0U){
		log_error("SMMU zero-global setup error %d count %u dt %u",
			error,fixture->hw.irq_count,fixture->hw.irq_dt_count);
		r=smmu_irq_fail("accept #global-interrupts=0 with context IRQs");
		goto out;
	}
	if(smmu_request_context_irq(&fixture->hw,0U)||
	   smmu_request_context_irq(&fixture->hw,1U)||fixture->hw.irq_count!=2U){
		r=smmu_irq_fail("request every bank IRQ from a zero-global DT");
		goto out;
	}
	r=0;
out:
	smmu_irq_fixture_cleanup(fixture);
	return r;
}

static int smmu_irq_combined_case(void){
	static const unsigned numbers[]={1,1,1};
	smmu_irq_fixture*fixture=zalloc(sizeof(*fixture));
	int error,r=EIO;
	if(!fixture)return ENOMEM;
	if(smmu_irq_fixture_init(fixture,2U,1,numbers,ARRAY_SIZE(numbers)))goto out;
	error=smmu_setup_irqs(&fixture->hw);
	if(error||fixture->hw.irq_count!=1U){
		log_error("SMMU combined global setup error %d count %u",error,
			fixture->hw.irq_count);
		r=smmu_irq_fail("register one handler for a repeated combined IRQ");
		goto out;
	}
	if(smmu_request_context_irq(&fixture->hw,0U)||
	   smmu_request_context_irq(&fixture->hw,1U)||fixture->hw.irq_count!=3U){
		r=smmu_irq_fail("share combined IRQ between DT slots");
		goto out;
	}
	smmu_release_context_irq(&fixture->hw,0U);
	if(fixture->hw.irq_count!=2U||fixture->hw.irq_owner[0]!=SMMU_IRQ_GLOBAL||
	   !smmu_context_irq_owned(&fixture->hw,1U)){
		r=smmu_irq_fail("keep the shared handler until the last owner leaves");
		goto out;
	}
	r=0;
out:
	smmu_irq_fixture_cleanup(fixture);
	return r;
}

static int smmu_irq_split_case(void){
	static const unsigned numbers[]={1,2,3};
	smmu_irq_fixture*fixture=zalloc(sizeof(*fixture));
	int error,r=EIO;
	if(!fixture)return ENOMEM;
	if(smmu_irq_fixture_init(fixture,2U,3,numbers,ARRAY_SIZE(numbers)))goto out;
	error=smmu_setup_irqs(&fixture->hw);
	if(error!=EINVAL||fixture->hw.irq_count){
		log_error("SMMU IRQ split setup error %d count %u",error,fixture->hw.irq_count);
		r=smmu_irq_fail("reserve an interrupt for every context bank");
	}else r=0;
out:
	smmu_irq_fixture_cleanup(fixture);
	return r;
}

static int smmu_irq_limit_case(void){
	static const unsigned numbers[]={1,2};
	smmu_irq_fixture*fixture=zalloc(sizeof(*fixture));
	int r=EIO;
	if(!fixture)return ENOMEM;
	if(smmu_irq_fixture_init(fixture,SMMU_MAX_CONTEXTS+1U,1,numbers,ARRAY_SIZE(numbers)))goto out;
	if(smmu_setup_irqs(&fixture->hw)!=E2BIG||fixture->hw.irq_count){
		r=smmu_irq_fail("reject a context count beyond the ownership table");
		goto out;
	}
	r=0;
out:
	smmu_irq_fixture_cleanup(fixture);
	return r;
}

static int smmu_irq_duplicate_case(void){
	static const unsigned shared_context[]={1,2,2};
	smmu_irq_fixture*fixture=zalloc(sizeof(*fixture));
	int error,r=EIO;
	if(!fixture)return ENOMEM;
	if(smmu_irq_fixture_init(fixture,2U,1,shared_context,ARRAY_SIZE(shared_context)))goto out;
	error=smmu_setup_irqs(&fixture->hw);
	if(error||(error=smmu_request_context_irq(&fixture->hw,0U))){
		log_error("SMMU duplicate context setup error %d count %u",error,fixture->hw.irq_count);
		goto fail;
	}
	error=smmu_request_context_irq(&fixture->hw,1U);
	if(error||fixture->hw.irq_count!=3U||
	   (!smmu_context_irq_owned(&fixture->hw,0U)&&
	    !smmu_context_irq_owned(&fixture->hw,1U))){
		log_error("SMMU duplicate context request error %d count %u",error,fixture->hw.irq_count);
		goto fail;
	}
	smmu_release_context_irq(&fixture->hw,0U);
	if(fixture->hw.irq_count!=2U||
	   (!smmu_context_irq_owned(&fixture->hw,0U)&&
	    !smmu_context_irq_owned(&fixture->hw,1U))){
		r=smmu_irq_fail("keep a shared context claim until the last owner leaves");
		goto out;
	}
	r=0;
	goto out;
fail:
	r=smmu_irq_fail("share duplicate context IRQs under one local owner");
out:
	smmu_irq_fixture_cleanup(fixture);
	return r;
}

static int smmu_irq_firmware_context_case(void){
	static const unsigned numbers[]={1,2,3};
	smmu_irq_fixture*fixture=zalloc(sizeof(*fixture));
	int r=EIO;
	if(!fixture)return ENOMEM;
	if(smmu_irq_fixture_init(fixture,2U,1,numbers,ARRAY_SIZE(numbers)))goto out;
	if(smmu_setup_irqs(&fixture->hw))goto fail;
	fixture->hw.base=fixture->registers;
	fixture->hw.size=sizeof(fixture->registers);
	fixture->hw.skip_init=true;
	fixture->hw.stream_match=true;
	fixture->hw.streams=fixture->streams;
	fixture->hw.num_mapping_groups=2U;
	smmu_write(&fixture->hw,SMMU_GR0_SMR(0U),SMMU_SMR_VALID|0x20U);
	smmu_write(&fixture->hw,SMMU_GR0_S2CR(0U),1U);
	if(smmu_preserve_firmware_streams(&fixture->hw)!=1U||
	   !fixture->hw.context_owned[1U])
		goto fail;
	if(smmu_request_context_irq(&fixture->hw,1U)!=EBUSY||
	   fixture->hw.irq_count!=1U)
		goto fail;
	r=0;
	goto out;
fail:
	r=smmu_irq_fail("leave a preserved firmware context IRQ alone");
out:
	smmu_irq_fixture_cleanup(fixture);
	return r;
}

static int smmu_irq_foreign_case(void){
	static const unsigned numbers[]={1,2,3};
	smmu_irq_fixture*fixture=zalloc(sizeof(*fixture));
	irq_type type;
	unsigned irq=IRQ_SPURIOUS;
	int r=EIO,registered=0;
	if(!fixture)return ENOMEM;
	if(smmu_irq_fixture_init(fixture,2U,1,numbers,ARRAY_SIZE(numbers)))goto out;
	if(smmu_setup_irqs(&fixture->hw))goto fail;
	if(of_irq_get(&fixture->dev.of,1,&irq,&type))goto fail;
	if(irq_register(irq,smmu_irq_foreign,fixture,"smmu-firmware-irq"))goto fail;
	registered=1;
	if(smmu_request_context_irq(&fixture->hw,0U)!=EBUSY||fixture->hw.irq_count!=1U)
		goto fail;
	r=0;
	goto out;
fail:
	r=smmu_irq_fail("leave a firmware-owned IRQ untouched");
out:
	if(registered)(void)irq_unregister_handler(irq,smmu_irq_foreign,fixture);
	smmu_irq_fixture_cleanup(fixture);
	return r;
}

static int smmu_irq_program_failure_case(void){
	static const unsigned numbers[]={1,2,3};
	smmu_irq_fixture*fixture=zalloc(sizeof(*fixture));
	arm_lpae_page root={.dma=0x1000};
	arm_smmu_domain domain={0};
	int r=EIO,error;
	if(!fixture)return ENOMEM;
	if(smmu_irq_fixture_init(fixture,2U,1,numbers,ARRAY_SIZE(numbers)))goto out;
	if(smmu_setup_irqs(&fixture->hw))goto fail;
	fixture->hw.base=fixture->registers;
	fixture->hw.size=sizeof(fixture->registers);
	fixture->hw.pgshift=12U;
	fixture->hw.numpage=2U;
	fixture->hw.profile=&smmu_irq_profile_v2;
	domain.hw=&fixture->hw;
	domain.core.private=&domain;
	domain.core.dma_direct=true;
	domain.table.root=&root;
	domain.table.iova_bits=48U;
	domain.context_bank=1U;
	domain.asid=2U;
	smmu_write(&fixture->hw,SMMU_GR0_TLBGSTATUS,SMMU_TLB_ACTIVE);
	error=smmu_program_context(&domain);
	if(error!=ETIMEDOUT||fixture->hw.irq_count!=1U){
		r=smmu_irq_fail("release a context IRQ after programming fails");
		goto out;
	}
	r=0;
	goto out;
fail:
	r=smmu_irq_fail("prepare the context programming failure fixture");
out:
	smmu_irq_fixture_cleanup(fixture);
	return r;
}

static int smmu_irq_handoff_case(void){
	static const unsigned numbers[]={1,2,3};
	smmu_irq_fixture*fixture=zalloc(sizeof(*fixture));
	arm_lpae_page root={.dma=0x1000};
	arm_smmu_domain domain={0};
	irq_type type;
	unsigned irq=IRQ_SPURIOUS;
	uint32_t cb;
	int r=EIO;
	if(!fixture)return ENOMEM;
	if(smmu_irq_fixture_init(fixture,2U,1,numbers,ARRAY_SIZE(numbers)))goto out;
	if(smmu_setup_irqs(&fixture->hw))goto fail;
	if(of_irq_get(&fixture->dev.of,2,&irq,&type))goto fail;
	fixture->hw.base=fixture->registers;
	fixture->hw.size=sizeof(fixture->registers);
	fixture->hw.pgshift=12U;
	fixture->hw.numpage=2U;
	fixture->hw.profile=&smmu_irq_profile_v2;
	fixture->hw.skip_init=true;
	fixture->hw.stream_match=true;
	fixture->hw.streams=fixture->streams;
	fixture->hw.num_mapping_groups=2U;
	smmu_write(&fixture->hw,SMMU_GR0_SMR(0U),SMMU_SMR_VALID|0x20U);
	smmu_write(&fixture->hw,SMMU_GR0_S2CR(0U),1U);
	if(smmu_preserve_firmware_streams(&fixture->hw)!=1U)goto fail;
	cb=smmu_context_base(&fixture->hw,1U);
	smmu_write(&fixture->hw,cb+SMMU_CB_SCTLR,SMMU_SCTLR_M|SMMU_SCTLR_CFCFG);
	uint64_t old_ttbr=((uint64_t)7U<<48)|0x7000U;
	memcpy(fixture->registers+cb+SMMU_CB_TTBR0,&old_ttbr,sizeof(old_ttbr));
	domain.hw=&fixture->hw;
	domain.core.private=&domain;
	domain.core.dma_direct=false;
	domain.table.root=&root;
	domain.table.iova_bits=48U;
	domain.context_bank=1U;
	domain.asid=2U;
	domain.handoff_context=true;
	fixture->hw.test_mmio=&smmu_irq_mmio;
	fixture->hw.test_data=fixture;
	if(smmu_program_context(&domain)||fixture->hw.irq_count!=2U||
	   (smmu_read(&fixture->hw,cb+SMMU_CB_SCTLR)&(SMMU_SCTLR_M|SMMU_SCTLR_CFCFG))!=
	   (SMMU_SCTLR_M|SMMU_SCTLR_CFCFG)||fixture->sctlr_clear||
	   !fixture->epd_enter||!fixture->transition_translating||
	   !fixture->old_tlbi||fixture->old_tlbi_asid!=7U||!fixture->old_tlbi_translating||!fixture->old_tlbi_epd||
	   !fixture->old_sync||fixture->old_sync<=fixture->old_tlbi||
	   !fixture->epd_program||fixture->epd_program<=fixture->old_sync||
	   !fixture->new_tlbi||fixture->new_tlbi_asid!=2U||fixture->new_tlbi<=fixture->epd_program||
	   !fixture->new_sync||fixture->new_sync<=fixture->new_tlbi||
	   !fixture->transition_ttbr||fixture->transition_ttbr<=fixture->new_sync||
	   !fixture->sctlr_final||fixture->sctlr_final<=fixture->transition_ttbr||
	   !fixture->epd_clear||fixture->epd_clear<=fixture->sctlr_final||
	   !fixture->sctlr_restore||fixture->sctlr_restore<=fixture->epd_clear||
	   (fixture->epd_sctlr&SMMU_SCTLR_CFCFG)||!fixture->resume_after_epd||
	   (fixture->sctlr_program_value&SMMU_SCTLR_CFCFG)||
	   !(fixture->sctlr_restore_value&SMMU_SCTLR_CFCFG)||
	   (fixture->clear_tcr&SMMU_TCR_EPD0)||!(fixture->clear_tcr&SMMU_TCR_EPD1)||
	   fixture->transition_root!=((root.dma&ARM_LPAE_ADDR_MASK)|((uint64_t)domain.asid<<48))){
		log_debug("order epd %u/%u/%u old %u/%u/%u/%u/%u new %u/%u/%u ttbr %u sctlr %u clear %u/%#x root %#"FMT_H64,
			fixture->epd_enter,fixture->epd_program,fixture->epd_clear,
			fixture->old_tlbi,fixture->old_sync,fixture->old_tlbi_asid,
			fixture->old_tlbi_translating,fixture->old_tlbi_epd,
			fixture->new_tlbi,fixture->new_sync,fixture->new_tlbi_asid,
			fixture->transition_ttbr,fixture->sctlr_final,
			fixture->epd_clear,fixture->clear_tcr,fixture->transition_root);
		log_debug("fault sctlr %#x/%#x/%#x resume %u restore %u",
			fixture->epd_sctlr,fixture->sctlr_program_value,
			fixture->sctlr_restore_value,fixture->resume_after_epd,
			fixture->sctlr_restore);
		r=smmu_irq_fail("switch tables only after disabling and invalidating the old context");
		goto out;
	}
	fixture->hw.context_active[1]=true;
	smmu_write(&fixture->hw,cb+SMMU_CB_FSR,SMMU_FSR_SS|SMMU_FSR_TF);
	smmu_write(&fixture->hw,cb+SMMU_CB_RESUME,0);
	uintn_t flags=irq_save();
	bool handled=smmu_fault_irq(irq,&fixture->hw);
	irq_restore(flags);
	if(!handled||smmu_read(&fixture->hw,cb+SMMU_CB_RESUME)!=SMMU_RESUME_TERMINATE){
		r=smmu_irq_fail("terminate a stall on a reused context after its tables change");
		goto out;
	}
	r=0;
	goto out;
fail:
	r=smmu_irq_fail("prepare the reused firmware context fixture");
out:
	smmu_irq_fixture_cleanup(fixture);
	return r;
}

static int smmu_irq_unpublished_case(void){
	static const unsigned numbers[]={1,2,3};
	smmu_irq_fixture*fixture=zalloc(sizeof(*fixture));
	uint32_t cb;
	int r=EIO;
	if(!fixture)return ENOMEM;
	if(smmu_irq_fixture_init(fixture,2U,1,numbers,ARRAY_SIZE(numbers)))goto out;
	if(smmu_setup_irqs(&fixture->hw)||smmu_request_context_irq(&fixture->hw,1U))goto fail;
	fixture->hw.base=fixture->registers;
	fixture->hw.size=sizeof(fixture->registers);
	fixture->hw.pgshift=12U;
	fixture->hw.numpage=2U;
	fixture->hw.profile=&smmu_irq_profile_v2;
	cb=smmu_context_base(&fixture->hw,1U);
	smmu_write(&fixture->hw,cb+SMMU_CB_SCTLR,SMMU_SCTLR_CFIE|SMMU_SCTLR_CFRE);
	smmu_write(&fixture->hw,cb+SMMU_CB_FSR,SMMU_FSR_SS|SMMU_FSR_TF);
	smmu_write(&fixture->hw,cb+SMMU_CB_RESUME,0);
	uintn_t flags=irq_save();
	bool handled=smmu_fault_irq(0,&fixture->hw);
	irq_restore(flags);
	if(!handled||fixture->hw.context_active[1]||
	   smmu_read(&fixture->hw,cb+SMMU_CB_RESUME)!=SMMU_RESUME_TERMINATE){
		r=smmu_irq_fail("service a fault on an IRQ-owned context before publishing it");
		goto out;
	}
	(void)flush_work(&fixture->hw.fault_work);
	if(!(smmu_read(&fixture->hw,cb+SMMU_CB_SCTLR)&SMMU_SCTLR_CFIE)){
		r=smmu_irq_fail("re-enable faults on an unpublished IRQ-owned context");
		goto out;
	}
	r=0;
	goto out;
fail:
	r=smmu_irq_fail("prepare the unpublished context fixture");
out:
	smmu_irq_fixture_cleanup(fixture);
	return r;
}

static int smmu_irq_shared_unpublished_case(void){
	static const unsigned numbers[]={1};
	smmu_irq_fixture*fixture=zalloc(sizeof(*fixture));
	irq_type type;
	unsigned irq=IRQ_SPURIOUS;
	uint32_t cb;
	int error,r=EIO;
	if(!fixture)return ENOMEM;
	if(smmu_irq_fixture_init(fixture,2U,-1,numbers,ARRAY_SIZE(numbers)))goto out;
	if((error=smmu_setup_irqs(&fixture->hw))){
		log_error("SMMU shared unpublished setup error %d",error);
		goto fail;
	}
	if((error=of_irq_get(&fixture->dev.of,0,&irq,&type))){
		log_error("SMMU shared unpublished IRQ error %d",error);
		goto fail;
	}
	if((error=smmu_request_handoff_irq(&fixture->hw,1U))){
		log_error("SMMU shared unpublished ownership error %d",error);
		goto fail;
	}
	fixture->hw.base=fixture->registers;
	fixture->hw.size=sizeof(fixture->registers);
	fixture->hw.pgshift=12U;
	fixture->hw.numpage=2U;
	fixture->hw.profile=&smmu_irq_profile_v2;
	cb=smmu_context_base(&fixture->hw,1U);
	smmu_write(&fixture->hw,cb+SMMU_CB_SCTLR,SMMU_SCTLR_CFIE|SMMU_SCTLR_CFRE);
	smmu_write(&fixture->hw,cb+SMMU_CB_FSR,SMMU_FSR_SS|SMMU_FSR_TF);
	smmu_write(&fixture->hw,cb+SMMU_CB_RESUME,0);
	uintn_t flags=irq_save();
	bool handled=smmu_fault_irq(irq,&fixture->hw);
	irq_restore(flags);
	if(!handled||fixture->hw.context_active[1]||
	   smmu_read(&fixture->hw,cb+SMMU_CB_RESUME)!=SMMU_RESUME_TERMINATE){
		r=smmu_irq_fail("service an unpublished context on the shared fault IRQ");
		goto out;
	}
	(void)flush_work(&fixture->hw.fault_work);
	if(!(smmu_read(&fixture->hw,cb+SMMU_CB_SCTLR)&SMMU_SCTLR_CFIE)){
		r=smmu_irq_fail("re-enable faults on a shared unpublished context");
		goto out;
	}
	r=0;
	goto out;
fail:
	r=smmu_irq_fail("prepare the shared unpublished context fixture");
out:
	smmu_irq_fixture_cleanup(fixture);
	return r;
}

static int smmu_irq_domain_free_case(void){
	static const unsigned numbers[]={1,2,3};
	smmu_irq_fixture*fixture=zalloc(sizeof(*fixture));
	arm_smmu_domain*domain=NULL;
	int r=EIO;
	if(!fixture)return ENOMEM;
	if(smmu_irq_fixture_init(fixture,2U,1,numbers,ARRAY_SIZE(numbers)))goto out;
	if(smmu_setup_irqs(&fixture->hw)||smmu_request_context_irq(&fixture->hw,1U))goto fail;
	if(!(domain=zalloc(sizeof(*domain)))){r=ENOMEM;goto out;}
	domain->core.private=domain;
	domain->hw=&fixture->hw;
	domain->context_bank=1U;
	domain->owns_context=true;
	domain->allocation_refs=1U;
	fixture->hw.context_owned[1]=true;
	fixture->hw.base=fixture->registers;
	fixture->hw.size=sizeof(fixture->registers);
	fixture->hw.pgshift=12U;
	fixture->hw.numpage=2U;
	uint32_t sctlr=smmu_context_base(&fixture->hw,1U)+SMMU_CB_SCTLR;
	smmu_write(&fixture->hw,sctlr,SMMU_SCTLR_M);
	smmu_domain_free(&domain->core);
	domain=NULL;
	if(fixture->hw.context_owned[1]||smmu_read(&fixture->hw,sctlr)){
		r=smmu_irq_fail("disable and release the context bank with its domain");
		goto out;
	}
	if(fixture->hw.irq_count!=1U){
		r=smmu_irq_fail("release a context IRQ with its domain");
		goto out;
	}
	r=0;
	goto out;
fail:
	r=smmu_irq_fail("prepare the domain teardown fixture");
out:
	free(domain);
	smmu_irq_fixture_cleanup(fixture);
	return r;
}

static int smmu_irq_selftest(void){
	unsigned failed=0;
	failed+=!!smmu_irq_boundary_case();
	failed+=!!smmu_irq_zero_case();
	failed+=!!smmu_irq_combined_case();
	failed+=!!smmu_irq_split_case();
	failed+=!!smmu_irq_limit_case();
	failed+=!!smmu_irq_duplicate_case();
	failed+=!!smmu_irq_firmware_context_case();
	failed+=!!smmu_irq_foreign_case();
	failed+=!!smmu_irq_program_failure_case();
	failed+=!!smmu_irq_handoff_case();
	failed+=!!smmu_irq_unpublished_case();
	failed+=!!smmu_irq_shared_unpublished_case();
	failed+=!!smmu_irq_domain_free_case();
	if(failed)return EIO;
	log_debug("SMMU IRQs honor global, context, firmware and teardown ownership");
	return 0;
}

REGISTER_DRIVER_SELFTEST(arm_smmu_irq,"arm-smmu-irq","SMMU context IRQ ownership",
	smmu_irq_selftest,SELFTEST_DEFAULT);
