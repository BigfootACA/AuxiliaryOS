// SPDX-License-Identifier: GPL-2.0-only
#define TAG "qcom-iommu-test"
#include<defines.h>
#include<kernel/core/initdata.h>
#include"../../drivers/soc/iommu/qcom-iommu/qcom-iommu.h"
#include<errno.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/tests/selftest.h>

extern const unsigned char _binary_msm8916_mainline_dtb_start[];
extern const unsigned char _binary_msm8916_mainline_dtb_end[];
extern const unsigned char _binary_msm8916_downstream_dtb_start[];
extern const unsigned char _binary_msm8916_downstream_dtb_end[];

typedef struct qcom_iommu_test_paths{
	const char*apps;
	const char*gpu;
	const char*apps_contexts[3];
	const char*gpu_contexts[2];
	const char*mdp;
	const char*vfe;
	const char*venus;
	const char*gpu_consumer;
}qcom_iommu_test_paths;

static const qcom_iommu_test_paths qcom_iommu_mainline_paths={
	.apps="/apps-smmu",
	.gpu="/gpu-iommu@1f08000",
	.apps_contexts={
		"/apps-smmu/context@3000",
		"/apps-smmu/context@4000",
		"/apps-smmu/context@5000",
	},
	.gpu_contexts={
		"/gpu-iommu@1f08000/context@1000",
		"/gpu-iommu@1f08000/context@2000",
	},
	.mdp="/mdp",
	.vfe="/vfe",
	.venus="/venus",
	.gpu_consumer="/gpu",
};

static const qcom_iommu_test_paths qcom_iommu_downstream_paths={
	.apps="/iommu@1ef0000",
	.gpu="/iommu@1f08000",
	.apps_contexts={
		"/iommu@1ef0000/iommu-ctx@3000",
		"/iommu@1ef0000/iommu-ctx@4000",
		"/iommu@1ef0000/iommu-ctx@5000",
	},
	.gpu_contexts={
		"/iommu@1f08000/iommu-ctx@1000",
		"/iommu@1f08000/iommu-ctx@2000",
	},
	.mdp="/mdp",
	.vfe="/vfe",
	.venus="/venus",
	.gpu_consumer="/gpu",
};

typedef struct qcom_iommu_test_clock_state{
	char tokens[3];
	unsigned gets[3];	unsigned enables;
	unsigned disables;	unsigned puts;
	bool missing_bus;
	bool missing_tbu;
}qcom_iommu_test_clock_state;

typedef struct qcom_iommu_test_secure_state{
	uint8_t memory[PAGE_SIZE*2U];
	unsigned size_calls;
	unsigned allocations;
	unsigned initializations;
	unsigned releases;
	int size_error;
	int init_error;
	int release_error;
}qcom_iommu_test_secure_state;

_Alignas(8) static uint64_t qcom_iommu_malformed_storage[1024];
static qcom_iommu_test_secure_state qcom_iommu_secure_mock;
static qcom_iommu_secure_table qcom_iommu_secure_test_table={
	.lock=mutex_initiator("qcom-iommu-test"),
};
static qcom_iommu_hw qcom_iommu_secure_test_hw;
static device qcom_iommu_secure_test_device;

static int qcom_iommu_test_tree(
	fdt*tree,const unsigned char*data,const unsigned char*end
){
	uintptr_t start=(uintptr_t)data,limit=(uintptr_t)end;
	if(!tree||!data||!end||limit<=start)return EINVAL;
	*tree=(fdt)data;
	return fdt_check_header(*tree)?EINVAL:0;
}

static int qcom_iommu_test_u32(
	fdt tree,int node,const char*name,uint32_t expected
){
	const fdt32_t*value;
	int length;
	value=fdt_getprop(tree,node,name,&length);
	if(!value||length!=(int)sizeof(*value)||fdt32_to_cpu(*value)!=expected)
		return EINVAL;
	return 0;
}

static int qcom_iommu_test_provider(
	fdt tree,const char*path,uint32_t secure_id,uint32_t tcu_clock
){
	static const char*const clock_names[]={"iface","bus"};
	static const uint32_t clock_ids[]={129U,0U};
	of_match*match=NULL;
	of_phandle_args clock_args={0};
	of_node provider={0};
	const driver*drv;
	int node,clock_node,r;
	if((node=of_path_offset(tree,path))<0)return ENOENT;
	if((r=qcom_iommu_test_u32(tree,node,"#address-cells",1U))!=0||
		(r=qcom_iommu_test_u32(tree,node,"#size-cells",1U))!=0||
		(r=qcom_iommu_test_u32(tree,node,"#iommu-cells",1U))!=0||
		(r=qcom_iommu_test_u32(tree,node,"qcom,iommu-secure-id",secure_id))!=0)
		return r;
	if(fdt_stringlist_count(tree,node,"compatible")!=2||
		fdt_stringlist_count(tree,node,"clock-names")!=2)return EINVAL;
	{
		int length;
		const char*compatible=fdt_stringlist_get(tree,node,"compatible",0,&length);
		if(!compatible||length!=(int)strlen("qcom,msm8916-iommu")||
			strcmp(compatible,"qcom,msm8916-iommu"))return EINVAL;
		compatible=fdt_stringlist_get(tree,node,"compatible",1,&length);
		if(!compatible||length!=(int)strlen("qcom,msm-iommu-v1")||
			strcmp(compatible,"qcom,msm-iommu-v1"))return EINVAL;
	}
	drv=driver_find_by_node(tree,node,&match);
	if(!drv||strcmp(drv->id,"qcom-iommu")||!match||
		strcmp(match->compatible,"qcom,msm8916-iommu"))return ENODEV;
	provider.fdt=&tree,provider.node=node;
	if(of_count_phandle_with_args(&provider,"clocks","#clock-cells")!=2||
		(clock_node=of_path_offset(tree,"/clock-controller"))<0)return EINVAL;
	for(unsigned i=0;i<ARRAY_SIZE(clock_names);i++){
		int length;
		const char*name=fdt_stringlist_get(tree,node,"clock-names",i,&length);
		if(!name||length!=(int)strlen(clock_names[i])||
			strcmp(name,clock_names[i]))return EINVAL;
		if((r=of_parse_phandle_with_args(
			&provider,"clocks","#clock-cells",(int)i,&clock_args
		))!=0||clock_args.node.node!=clock_node||clock_args.args_count!=1)
			return r?:EINVAL;
		if(clock_args.args[0]!=(i? tcu_clock:clock_ids[i]))return EINVAL;
	}
	return 0;
}

static int qcom_iommu_test_context(
	fdt tree,const char*path,uint32_t asid,uint64_t base,uint32_t irq,bool secure
){
	const fdt32_t*interrupts;
	of_node node={0};
	const char*compatible;
	uint32_t actual_asid;
	uint64_t actual_base,size;
	bool needs_secure,secured;
	int offset,length,r;
	if((offset=of_path_offset(tree,path))<0)return ENOENT;
	node.fdt=&tree,node.node=offset;
	if((r=qcom_iommu_context_resource(
		&node,&actual_asid,&actual_base,&size
	))!=0||actual_asid!=asid||actual_base!=base||size!=0x1000U)return r?:EINVAL;
	interrupts=fdt_getprop(tree,offset,"interrupts",&length);
	if(!interrupts||length!=3*(int)sizeof(*interrupts)||
		fdt32_to_cpu(interrupts[0])!=0U||
		fdt32_to_cpu(interrupts[1])!=irq||
		fdt32_to_cpu(interrupts[2])!=4U)return EINVAL;
	compatible=fdt_stringlist_get(tree,offset,"compatible",0,&length);
	if(!compatible)return EINVAL;
	if(qcom_iommu_context_security(
		compatible,&needs_secure,&secured
	)!=0||needs_secure!=secure||secured)return EINVAL;
	return 0;
}

static int qcom_iommu_test_consumer(
	fdt tree,const char*path,const char*provider_path,
	const uint32_t*asids,unsigned count
){
	of_node consumer={0};
	of_phandle_args args={0};
	int node,provider,r;
	if((node=of_path_offset(tree,path))<0||
		(provider=of_path_offset(tree,provider_path))<0)return ENOENT;
	consumer.fdt=&tree,consumer.node=node;
	if(of_count_phandle_with_args(&consumer,"iommus","#iommu-cells")!=(int)count)
		return EINVAL;
	for(unsigned i=0;i<count;i++){
		if((r=of_parse_phandle_with_args(
			&consumer,"iommus","#iommu-cells",(int)i,&args
		))!=0||args.node.node!=provider||args.args_count!=1||args.args[0]!=asids[i])
			return r?:EINVAL;
	}
	return 0;
}

static int qcom_iommu_test_fixture(
	const unsigned char*data,const unsigned char*end,
	const qcom_iommu_test_paths*paths
){
	static const uint32_t apps_asids[]={3U,4U,5U};
	static const uint32_t gpu_asids[]={1U,2U};
	static const uint32_t mdp_asids[]={4U};
	static const uint32_t vfe_asids[]={3U};
	static const uint32_t venus_asids[]={5U};
	static const uint32_t apps_irqs[]={70U,70U,70U};
	static const uint32_t gpu_irqs[]={241U,242U};
	fdt tree;
	int r;
	if(!paths)return EINVAL;
	if((r=qcom_iommu_test_tree(&tree,data,end))!=0)return r;
	if((r=qcom_iommu_test_provider(tree,paths->apps,17U,139U))!=0||
		(r=qcom_iommu_test_provider(tree,paths->gpu,18U,140U))!=0)return r;
	for(unsigned i=0;i<ARRAY_SIZE(apps_asids);i++)
		if((r=qcom_iommu_test_context(
			tree,paths->apps_contexts[i],apps_asids[i],
			0x01e20000U+(uint64_t)apps_asids[i]*QCOM_IOMMU_CTX_STRIDE,
			apps_irqs[i],i!=1U
		))!=0)return r;
	for(unsigned i=0;i<ARRAY_SIZE(gpu_asids);i++)
		if((r=qcom_iommu_test_context(
			tree,paths->gpu_contexts[i],gpu_asids[i],
			0x01f08000U+(uint64_t)gpu_asids[i]*QCOM_IOMMU_CTX_STRIDE,
			gpu_irqs[i],false
		))!=0)return r;
	if((r=qcom_iommu_test_consumer(
		tree,paths->mdp,paths->apps,mdp_asids,ARRAY_SIZE(mdp_asids)
	))!=0||
		(r=qcom_iommu_test_consumer(
			tree,paths->vfe,paths->apps,vfe_asids,ARRAY_SIZE(vfe_asids)
		))!=0||
		(r=qcom_iommu_test_consumer(
			tree,paths->venus,paths->apps,venus_asids,ARRAY_SIZE(venus_asids)
		))!=0||
		(r=qcom_iommu_test_consumer(
			tree,paths->gpu_consumer,paths->gpu,gpu_asids,ARRAY_SIZE(gpu_asids)
		))!=0)return r;
	return 0;
}

static int qcom_iommu_test_asid_decode(void){
	uint32_t asid;
	if(qcom_iommu_asid_from_reg(0x1000,false,0,&asid)||asid!=1)return EINVAL;
	if(qcom_iommu_asid_from_reg(0x2000,false,0,&asid)||asid!=2)return EINVAL;
	if(qcom_iommu_asid_from_reg(0x4004,true,9,&asid)||asid!=9)return EINVAL;
	if(qcom_iommu_asid_from_reg(0x4001,false,0,&asid)!=EINVAL)return EINVAL;
	if(qcom_iommu_asid_from_reg(0x100000,false,0,&asid)!=ERANGE)return EINVAL;
	return 0;
}

static int qcom_iommu_test_malformed_reg(void){
	uint32_t short_reg[]={cpu_to_fdt32(0x4000)};
	fdt source,malformed=qcom_iommu_malformed_storage;
	of_node node={0};
	int context,r;
	if((r=qcom_iommu_test_tree(
		&source,_binary_msm8916_mainline_dtb_start,
		_binary_msm8916_mainline_dtb_end
	))!=0)return r;
	if(fdt_open_into(source,malformed,sizeof(qcom_iommu_malformed_storage)))return EIO;
	context=of_path_offset(malformed,"/apps-smmu/context@4000");
	if(context<0||fdt_setprop(malformed,context,"reg",short_reg,sizeof(short_reg)))
		return EIO;
	node.fdt=&malformed,node.node=context;
	return qcom_iommu_context_resource(&node,NULL,NULL,NULL)==EINVAL?0:EINVAL;
}

static int qcom_iommu_test_contexts(void){
	qcom_iommu_hw hw={0};
	qcom_iommu_ctx first={.asid=3,.irq=70,.irq_type=IRQ_TYPE_LEVEL_HIGH};
	qcom_iommu_ctx second={.asid=4,.irq=70,.irq_type=IRQ_TYPE_LEVEL_HIGH};
	bool secure,secured;
	if(qcom_iommu_context_slot_add(&hw,&first)||
		qcom_iommu_context_slot_add(&hw,&second))return EINVAL;
	if(hw.context_count!=2||hw.max_asid!=4||
		qcom_iommu_context_slot_add(&hw,&second)!=EEXIST)return EINVAL;
	if(qcom_iommu_validate_shared_irq(&hw,70,IRQ_TYPE_LEVEL_HIGH))return EINVAL;
	if(qcom_iommu_validate_shared_irq(&hw,70,IRQ_TYPE_LEVEL_LOW)!=EINVAL)return EINVAL;
	if(qcom_iommu_context_security("qcom,msm-iommu-v1-sec",&secure,&secured)||
		!secure||secured)return EINVAL;
	if(qcom_iommu_context_security("qcom,msm-iommu-v2-sec",&secure,&secured)||
		!secure||!secured)return EINVAL;
	if(qcom_iommu_context_security("qcom,unknown-iommu",&secure,&secured)!=ENODEV)
		return EINVAL;
	return 0;
}

static int qcom_iommu_test_clock_get(
	void*arg,device*dev,const char*name,bool required,clk**out
){
	qcom_iommu_test_clock_state*state=arg;
	unsigned index;
	(void)dev;
	if(!strcmp(name,"iface"))index=0;
	else if(!strcmp(name,"bus"))index=1;
	else if(!strcmp(name,"tbu"))index=2;
	else return EINVAL;
	state->gets[index]++;
	if(index==1&&state->missing_bus)return EPROBE_DEFER;
	if(index==2&&state->missing_tbu){
		if(required)return EPROBE_DEFER;
		*out=NULL;
		return 0;
	}
	*out=(clk*)&state->tokens[index];
	return 0;
}

static int qcom_iommu_test_clock_enable(void*arg,clk*clock){
	qcom_iommu_test_clock_state*state=arg;
	(void)clock;
	state->enables++;
	return 0;
}

static void qcom_iommu_test_clock_disable(void*arg,clk*clock){
	qcom_iommu_test_clock_state*state=arg;
	(void)clock;
	state->disables++;
}

static void qcom_iommu_test_clock_put(void*arg,clk*clock){
	qcom_iommu_test_clock_state*state=arg;
	(void)clock;
	state->puts++;
}

static const qcom_iommu_clock_ops qcom_iommu_test_clock_ops={
	.get=qcom_iommu_test_clock_get,
	.enable=qcom_iommu_test_clock_enable,
	.disable=qcom_iommu_test_clock_disable,
	.put=qcom_iommu_test_clock_put,
};

static int qcom_iommu_test_clocks(void){
	qcom_iommu_test_clock_state state={.missing_bus=true};
	qcom_iommu_hw hw={0};
	device dev={0};
	int r=qcom_iommu_prepare_clocks(
		&hw,&dev,&qcom_iommu_test_clock_ops,&state
	);
	if(r!=EPROBE_DEFER||hw.clock_count||state.enables!=1||
		state.disables!=1||state.puts!=1)return EINVAL;
	state=(qcom_iommu_test_clock_state){.missing_tbu=true};
	if(qcom_iommu_prepare_clocks(
		&hw,&dev,&qcom_iommu_test_clock_ops,&state
	)!=0||hw.clock_count!=2)return EINVAL;
	qcom_iommu_release_clocks(&hw,&qcom_iommu_test_clock_ops,&state);
	if(hw.clock_count||state.disables!=2||state.puts!=2)return EINVAL;
	return 0;
}

static int qcom_iommu_test_secure_size(void*arg,uint32_t spare,size_t*out){
	qcom_iommu_test_secure_state*state=arg;
	(void)spare;
	state->size_calls++;
	if(state->size_error)return state->size_error;
	*out=sizeof(state->memory);
	return 0;
}

static int qcom_iommu_test_secure_allocate(
	void*arg,device*dev,size_t size,void**memory,uint64_t*physical
){
	qcom_iommu_test_secure_state*state=arg;
	(void)dev;
	if(size!=sizeof(state->memory))return EINVAL;
	state->allocations++;
	*memory=state->memory;
	*physical=0x400000U;
	return 0;
}

static int qcom_iommu_test_secure_initialize(
	void*arg,uint64_t physical,uint32_t size,uint32_t spare
){
	qcom_iommu_test_secure_state*state=arg;
	(void)spare;
	if(physical!=0x400000U||size!=sizeof(state->memory))return EINVAL;
	state->initializations++;
	return state->init_error;
}

static int qcom_iommu_test_secure_release(
	void*arg,device*dev,size_t size,void*memory,uint64_t physical
){
	qcom_iommu_test_secure_state*state=arg;
	(void)dev;
	if(size!=sizeof(state->memory)||memory!=state->memory||physical!=0x400000U)
		return EINVAL;
	state->releases++;
	return state->release_error;
}

static const qcom_iommu_secure_ops qcom_iommu_test_secure_ops={
	.size=qcom_iommu_test_secure_size,
	.allocate=qcom_iommu_test_secure_allocate,
	.initialize=qcom_iommu_test_secure_initialize,
	.release=qcom_iommu_test_secure_release,
};

static int qcom_iommu_test_secure_publish(void){
	qcom_iommu_test_secure_state*mock=&qcom_iommu_secure_mock;
	qcom_iommu_secure_table*table=&qcom_iommu_secure_test_table;
	qcom_iommu_hw*hw=&qcom_iommu_secure_test_hw;
	device*dev=&qcom_iommu_secure_test_device;
	int r;
	memzero(mock,sizeof(*mock));
	mock->init_error=EIO;
	table->memory=NULL,table->physical=0,table->size=0;
	table->initialized=false,table->allocation_valid=false;
	memzero(hw,sizeof(*hw));
	memzero(dev,sizeof(*dev));
	r=qcom_iommu_secure_table_setup(
		table,dev,&qcom_iommu_test_secure_ops,mock
	);
	if(r!=EIO||table->initialized||table->memory||mock->allocations!=1||
		mock->initializations!=1||mock->releases!=1)return EINVAL;
	hw->dev=dev;
	hw->context_count=1;
	hw->contexts_ready=true;
	hw->has_secure_context=true;
	hw->provider=(iommu_provider){
		.dev=dev,.ops=&qcom_iommu_ops,.iommu_cells=1,.private=hw,
	};
	if(qcom_iommu_publish_provider(hw)!=EPROBE_DEFER||hw->provider.registered)
		return EINVAL;
	mock->size_error=EPROBE_DEFER;
	if(qcom_iommu_secure_table_setup(
		table,dev,&qcom_iommu_test_secure_ops,mock
	)!=EPROBE_DEFER||table->memory||mock->allocations!=1)return EINVAL;
	mock->size_error=0,mock->init_error=0;
	if(qcom_iommu_secure_table_setup(
		table,dev,&qcom_iommu_test_secure_ops,mock
	)!=0||!table->initialized||!table->memory||mock->allocations!=2)return EINVAL;
	if(qcom_iommu_secure_table_setup(
		table,dev,&qcom_iommu_test_secure_ops,mock
	)!=0||mock->allocations!=2||mock->initializations!=2)return EINVAL;
	return 0;
}

static int qcom_iommu_test_secure_lifecycle(void){
	qcom_iommu_test_secure_state*mock=&qcom_iommu_secure_mock;
	qcom_iommu_secure_table table={
		.lock=mutex_initiator("qcom-iommu-test-lifecycle"),
	};
	device dev={0};
	memzero(mock,sizeof(*mock));
	if(qcom_iommu_secure_table_setup(
		&table,&dev,&qcom_iommu_test_secure_ops,mock
	)||qcom_iommu_secure_table_setup(
		&table,&dev,&qcom_iommu_test_secure_ops,mock
	)||table.users!=2U||mock->releases)return EINVAL;
	if(qcom_iommu_secure_table_teardown(
		&table,&dev,&qcom_iommu_test_secure_ops,mock
	)||!table.initialized||mock->releases)return EINVAL;
	if(qcom_iommu_secure_table_teardown(
		&table,&dev,&qcom_iommu_test_secure_ops,mock
	)||table.initialized||table.memory||mock->releases!=1U)return EINVAL;
	return qcom_iommu_secure_table_teardown(
		&table,&dev,&qcom_iommu_test_secure_ops,mock
	)==ENOENT?0:EINVAL;
}

typedef struct qcom_iommu_test_restore_state{
	unsigned calls;
	uint32_t fail_asid;
	int error;
}qcom_iommu_test_restore_state;

_Alignas(8) static uint32_t qcom_iommu_context_registers_test[2][0x800U/sizeof(uint32_t)];

static int qcom_iommu_test_restore(void*arg,uint32_t secure_id,uint32_t asid){
	qcom_iommu_test_restore_state*state=arg;
	(void)secure_id;
	state->calls++;
	return asid==state->fail_asid?state->error:0;
}

static int qcom_iommu_test_leaf(
	arm_lpae_pgtable*table,uint64_t iova,uint64_t*pte
){
	arm_lpae_page*page=table->root;
	for(unsigned level=table->start_level;level<=3U;level++){
		unsigned index=(unsigned)((iova>>(ARM_LPAE_PAGE_SHIFT+9U*(3U-level)))&0x1ffU);
		uint64_t descriptor=page->entries[index];
		if(!(descriptor&ARM_LPAE_VALID))return ENOENT;
		if(level==3U){*pte=descriptor;return 0;}
		if((descriptor&(ARM_LPAE_VALID|ARM_LPAE_TABLE))!=
			(ARM_LPAE_VALID|ARM_LPAE_TABLE))return EINVAL;
		for(page=table->pages;page;page=page->next)
			if((page->dma&ARM_LPAE_ADDR_MASK)==
				(descriptor&ARM_LPAE_ADDR_MASK))break;
		if(!page)return EFAULT;
	}
	return EFAULT;
}

static int qcom_iommu_test_domain(void){
	static device dev;
	static qcom_iommu_hw hw;
	static qcom_iommu_ctx apps,gpu;
	static qcom_iommu_test_restore_state restore;
	static device consumer,shared,collision;
	static iommu_fwspec specs[2]={
		{.args_count=1,.args={3}},
		{.args_count=1,.args={4}},
	};
	static iommu_fwspec app_spec={.args_count=1,.args={3}};
	iommu_domain*core=NULL,*other=NULL;
	qcom_iommu_domain*domain=NULL;
	static qcom_iommu_s1_regs regs;
	uint64_t physical,pte;
	size_t page=PAGE_SIZE;
	bool attached=false,shared_attached=false;
	unsigned stage=0;
	int r=EIO;
	memzero(qcom_iommu_context_registers_test,sizeof(qcom_iommu_context_registers_test));
	memzero(&dev,sizeof(dev));
	memzero(&hw,sizeof(hw));
	memzero(&apps,sizeof(apps));
	memzero(&gpu,sizeof(gpu));
	memzero(&consumer,sizeof(consumer));
	memzero(&shared,sizeof(shared));
	memzero(&collision,sizeof(collision));
	restore=(qcom_iommu_test_restore_state){.fail_asid=UINT32_MAX};
	strcpy(dev.id,"qcom-iommu-test");
	hw.dev=&dev;
	hw.secure_id=17;
	hw.contexts_ready=true;
	hw.restore_sec_cfg=qcom_iommu_test_restore;
	hw.restore_sec_cfg_arg=&restore;
	mutex_init(&hw.lock,"qcom-iommu-test-domain");
	hw.provider=(iommu_provider){
		.dev=&dev,.ops=&qcom_iommu_ops,.iommu_cells=1,.private=&hw,
	};
	apps=(qcom_iommu_ctx){
		.hw=&hw,.base=(uint8_t*)qcom_iommu_context_registers_test[0],
		.size=sizeof(qcom_iommu_context_registers_test[0]),.asid=3,
		.irq=70,.needs_secure_setup=true,
	};
	gpu=(qcom_iommu_ctx){
		.hw=&hw,.base=(uint8_t*)qcom_iommu_context_registers_test[1],
		.size=sizeof(qcom_iommu_context_registers_test[1]),.asid=4,
		.irq=70,
	};
	stage=1;
	if(qcom_iommu_context_slot_add(&hw,&apps)||
		qcom_iommu_context_slot_add(&hw,&gpu))goto out;
	stage=2;
	core=qcom_iommu_ops.domain_alloc(&hw.provider,&consumer,NULL,0);
	if(!core)goto out;
	core->provider=&hw.provider;
	domain=core->private;
	stage=3;
	if(qcom_iommu_context_registers(&domain->table,3,&regs)||
		(regs.ttbr0>>48)!=3U||
		(regs.ttbr0&ARM_LPAE_ADDR_MASK)!=domain->table.root->dma||
		regs.tcr2!=(QCOM_IOMMU_TCR2_SEP_UPSTREAM|QCOM_IOMMU_TCR2_PASIZE_40)||
		(regs.tcr&0x3fU)!=32U||
		(regs.tcr&((3U<<12)|(3U<<10)|(3U<<8)))!=QCOM_IOMMU_TCR_SH_OUTER||
		regs.mair!=ARM_LPAE_MAIR_ARM32)goto out;
	stage=4;
	attached=true;
	if(qcom_iommu_ops.attach_dev(core,&consumer,specs,ARRAY_SIZE(specs)))goto out;
	stage=5;
	if(restore.calls!=1U||apps.references!=1U||gpu.references!=1U||
		apps.domain!=core||gpu.domain!=core||
		(mmio_read32(apps.base+QCOM_IOMMU_CTX_SCTLR)&QCOM_IOMMU_SCTLR_M)==0||
		(mmio_read32(gpu.base+QCOM_IOMMU_CTX_SCTLR)&QCOM_IOMMU_SCTLR_M)==0)goto out;
	stage=6;
	if(qcom_iommu_ops.map(core,0xfffff000U,(UINT64_C(1)<<40)-page,page,IOMMU_READ))goto out;
	stage=7;
	physical=qcom_iommu_ops.iova_to_phys(core,0xfffff000U);
	if(physical!=(UINT64_C(1)<<40)-page||
		qcom_iommu_test_leaf(&domain->table,0xfffff000U,&pte)||!(pte&BIT(7))||
		((pte>>2)&7U)!=0U)goto out;
	if(qcom_iommu_ops.map(core,0x4000U,0x8000U,page,IOMMU_READ|IOMMU_CACHE)||
		qcom_iommu_test_leaf(&domain->table,0x4000U,&pte)||((pte>>2)&7U)!=1U||
		qcom_iommu_ops.unmap(core,0x4000U,page)!=page)goto out;
	if(qcom_iommu_ops.map(core,0x5000U,0x9000U,page,IOMMU_READ|IOMMU_MMIO)||
		qcom_iommu_test_leaf(&domain->table,0x5000U,&pte)||((pte>>2)&7U)!=2U||
		qcom_iommu_ops.unmap(core,0x5000U,page)!=page)goto out;
	stage=8;
	if(qcom_iommu_ops.map(core,UINT64_C(0x100000000),0x10000000U,page,IOMMU_READ)!=ERANGE||
		qcom_iommu_ops.map(core,0x1000U,UINT64_C(1)<<40,page,IOMMU_READ)!=ERANGE)goto out;
	stage=9;
	if(qcom_iommu_ops.map(core,0x200000U,0x400000U,0x200000U,
		IOMMU_READ|IOMMU_WRITE))goto out;
	stage=10;
	if(qcom_iommu_test_leaf(&domain->table,0x3ff000U,&pte)||
		qcom_iommu_ops.iova_to_phys(core,0x3ff000U)!=0x5ff000U)goto out;
	stage=11;
	if(qcom_iommu_ops.unmap(core,0x200000U,0x200000U)!=0x200000U||
		qcom_iommu_ops.unmap(core,0x200000U,0x200000U)!=0)goto out;
	stage=12;
	if(qcom_iommu_ops.unmap(core,0xfffff000U,page)!=page)goto out;
	stage=13;
	if(qcom_iommu_ops.map(core,0x7000U,0xa000U,2U*page,IOMMU_READ))goto out;
	if(arm_lpae_unmap(&domain->table,0x7000U,page)!=page)goto out;
	domain->unmap_iova=0x7000U;
	domain->unmap_size=2U*page;
	domain->unmap_done=page;
	if(qcom_iommu_ops.unmap(core,0x8000U,page)!=page||domain->unmap_done||
		qcom_iommu_ops.iova_to_phys(core,0x7000U)!=UINT64_MAX||
		qcom_iommu_ops.iova_to_phys(core,0x8000U)!=UINT64_MAX)goto out;
	mmio_write32(apps.base+QCOM_IOMMU_CTX_TLBSTATUS,QCOM_IOMMU_TLB_ACTIVE);
	if(qcom_iommu_tlb_sync_context(&apps)!=ETIMEDOUT)goto out;
	stage=14;
	mmio_write32(apps.base+QCOM_IOMMU_CTX_TLBSTATUS,0);
	if(qcom_iommu_ops.map(core,0xfffff000U,(UINT64_C(1)<<40)-page,page,
		IOMMU_READ))goto out;
	stage=15;
	mmio_write32(apps.base+QCOM_IOMMU_CTX_TLBSTATUS,QCOM_IOMMU_TLB_ACTIVE);
	if(qcom_iommu_ops.unmap(core,0xfffff000U,page)!=0||
		domain->unmap_done!=page||
		qcom_iommu_ops.map(core,0xfffff000U,(UINT64_C(1)<<40)-page,page,
			IOMMU_READ)!=EBUSY||
		qcom_iommu_ops.unmap(core,0xffffe000U,page)!=0)goto out;
	stage=16;
	mmio_write32(apps.base+QCOM_IOMMU_CTX_TLBSTATUS,0);
	if(qcom_iommu_ops.unmap(core,0xfffff000U,page)!=page||domain->unmap_done||
		qcom_iommu_ops.iova_to_phys(core,0xfffff000U)!=UINT64_MAX)goto out;
	stage=17;
	if(qcom_iommu_ops.map(core,0x1000U,0x2000U,page,IOMMU_READ))goto out;
	stage=18;
	qcom_iommu_ops.flush_all(core);
	if(qcom_iommu_ops.iova_to_phys(core,0x1000U)!=0x2000U)goto out;
	stage=19;
	if(qcom_iommu_complete_fault(&apps,QCOM_IOMMU_FSR_SS|BIT(1),EAGAIN)!=EAGAIN||
		mmio_read32(apps.base+QCOM_IOMMU_CTX_RESUME)!=0||
		qcom_iommu_ops.unmap(core,0x1000U,page)!=page)goto out;
	stage=20;
	if(qcom_iommu_ops.attach_dev(core,&shared,&app_spec,1U))goto out;
	shared_attached=true;
	stage=21;
	if(apps.references!=2U||qcom_iommu_ops.detach_dev(core,&shared)||
		apps.references!=1U)goto out;
	shared_attached=false;
	stage=22;
	other=qcom_iommu_ops.domain_alloc(&hw.provider,&collision,NULL,0);
	if(!other)goto out;
	other->provider=&hw.provider;
	stage=23;
	if(qcom_iommu_ops.attach_dev(other,&collision,&app_spec,1U)!=EBUSY)goto out;
	qcom_iommu_ops.domain_free(other);
	other=NULL;
	stage=24;
	mmio_write32(apps.base+QCOM_IOMMU_CTX_FSR,QCOM_IOMMU_FSR_SS|BIT(1));
	if(!qcom_iommu_fault_irq(apps.irq,&apps)||
		mmio_read32(apps.base+QCOM_IOMMU_CTX_RESUME)!=QCOM_IOMMU_RESUME_TERMINATE)
		goto out;
	stage=25;
	mmio_write32(apps.base+QCOM_IOMMU_CTX_FSR,0);
	mmio_write32(gpu.base+QCOM_IOMMU_CTX_FSR,0);
	if(qcom_iommu_fault_irq(gpu.irq,&gpu))goto out;
	stage=26;
	mmio_write32(apps.base+QCOM_IOMMU_CTX_TLBSTATUS,QCOM_IOMMU_TLB_ACTIVE);
	if(qcom_iommu_ops.detach_dev(core,&consumer)!=ETIMEDOUT||
		apps.references!=1U||!domain->attachments)goto out;
	stage=27;
	mmio_write32(apps.base+QCOM_IOMMU_CTX_TLBSTATUS,0);
	if(qcom_iommu_ops.detach_dev(core,&consumer))goto out;
	attached=false;
	stage=28;
	if(apps.references||gpu.references||apps.domain||gpu.domain)goto out;
	r=0;
	out:
	mmio_write32(apps.base+QCOM_IOMMU_CTX_TLBSTATUS,0);
	mmio_write32(gpu.base+QCOM_IOMMU_CTX_TLBSTATUS,0);
	if(shared_attached)(void)qcom_iommu_ops.detach_dev(core,&shared);
	if(attached)(void)qcom_iommu_ops.detach_dev(core,&consumer);
	if(other)qcom_iommu_ops.domain_free(other);
	if(core)qcom_iommu_ops.domain_free(core);
	if(r)log_error("legacy IOMMU domain test stopped at stage %u",stage);
	return r;
}

static int qcom_iommu_selftest(void){
	unsigned passed=0,failed=0;
#define CHECK(expression,message) do{ \
	if((expression)==0){log_debug("PASS: %s",message);passed++;} \
	else{log_error("FAIL: %s",message);failed++;} \
}while(0)
	CHECK(qcom_iommu_test_fixture(
		_binary_msm8916_mainline_dtb_start,_binary_msm8916_mainline_dtb_end,
		&qcom_iommu_mainline_paths
	),"mainline MSM8916 providers, contexts, clocks and consumers");
	CHECK(qcom_iommu_test_fixture(
		_binary_msm8916_downstream_dtb_start,_binary_msm8916_downstream_dtb_end,
		&qcom_iommu_downstream_paths
	),"downstream MSM8916 providers, contexts, clocks and consumers");
	CHECK(qcom_iommu_test_asid_decode(),"context ASID derivation and override bounds");
	CHECK(qcom_iommu_test_malformed_reg(),"truncated context reg is rejected");
	CHECK(qcom_iommu_test_contexts(),"duplicate ASIDs and compatible shared IRQs");
	CHECK(qcom_iommu_test_clocks(),"missing required clocks defer without leaked votes");
	CHECK(qcom_iommu_test_secure_publish(),
		"SCM setup failure releases untransferred memory and blocks publication");
	CHECK(qcom_iommu_test_secure_lifecycle(),
		"shared secure table is released only by its final user");
	CHECK(qcom_iommu_test_domain(),
		"legacy domains gate secure restore and retry partial unmap progress");
	log_info("=== Qualcomm legacy IOMMU self test: %u passed, %u failed ===",
		passed,failed);
#undef CHECK
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_iommu,"qcom-iommu",
	"Qualcomm legacy IOMMU discovery and secure setup",
	qcom_iommu_selftest,SELFTEST_DEFAULT);
