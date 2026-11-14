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
	domain.hw=&fixture->hw;
	domain.core.private=&domain;
	domain.core.dma_direct=true;
	domain.table.root=&root;
	domain.table.iova_bits=48U;
	domain.context_bank=1U;
	domain.asid=2U;
	domain.handoff_context=true;
	if(smmu_program_context(&domain)||fixture->hw.irq_count!=2U||
	   !(smmu_read(&fixture->hw,cb+SMMU_CB_SCTLR)&SMMU_SCTLR_CFCFG)){
		r=smmu_irq_fail("claim the fault IRQ of a reused firmware context");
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
	failed+=!!smmu_irq_domain_free_case();
	if(failed)return EIO;
	log_debug("SMMU IRQs honor global, context, firmware and teardown ownership");
	return 0;
}

REGISTER_DRIVER_SELFTEST(arm_smmu_irq,"arm-smmu-irq","SMMU context IRQ ownership",
	smmu_irq_selftest,SELFTEST_DEFAULT);
