// SPDX-License-Identifier: GPL-2.0-only
#define TAG "qcom-iommu-test"
#include<defines.h>
#include<kernel/core/initdata.h>
#include"../../drivers/soc/iommu/qcom-iommu/qcom-iommu.h"
#include<errno.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>

extern const unsigned char _binary_msm8916_mainline_dtb_start[];
extern const unsigned char _binary_msm8916_mainline_dtb_end[];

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

static int qcom_iommu_test_tree(fdt*tree){
	uintptr_t start=(uintptr_t)_binary_msm8916_mainline_dtb_start;
	uintptr_t end=(uintptr_t)_binary_msm8916_mainline_dtb_end;
	if(!tree||end<=start)return EINVAL;
	*tree=(fdt)_binary_msm8916_mainline_dtb_start;
	return fdt_check_header(*tree)?EINVAL:0;
}

static int qcom_iommu_test_resources(void){
	fdt tree;
	of_node node={0};
	uint32_t asid;
	uint64_t base,size;
	int path,r;
	if((r=qcom_iommu_test_tree(&tree))!=0)return r;
	path=fdt_path_offset(tree,"/apps-smmu/context@4000");
	if(path<0)return EINVAL;
	node.fdt=&tree,node.node=path;
	if((r=qcom_iommu_context_resource(&node,&asid,&base,&size))!=0)return r;
	if(asid!=4||base!=0x01e24000U||size!=0x1000U)return EINVAL;
	path=fdt_path_offset(tree,"/apps-smmu/context@3000");
	if(path<0)return EINVAL;
	node.node=path;
	if((r=qcom_iommu_context_asid(&node,&asid))!=0||asid!=3)return r?:EINVAL;
	path=fdt_path_offset(tree,"/apps-smmu/context@5000");
	if(path<0)return EINVAL;
	node.node=path;
	if((r=qcom_iommu_context_asid(&node,&asid))!=0||asid!=5)return r?:EINVAL;
	if(qcom_iommu_asid_from_reg(0x1000,false,0,&asid)||asid!=1)return EINVAL;
	if(qcom_iommu_asid_from_reg(0x2000,false,0,&asid)||asid!=2)return EINVAL;
	if(qcom_iommu_asid_from_reg(0x4004,true,9,&asid)||asid!=9)return EINVAL;
	if(qcom_iommu_asid_from_reg(0x4001,false,0,&asid)!=EINVAL)return EINVAL;
	if(qcom_iommu_asid_from_reg(0x100000,false,0,&asid)!=ERANGE)return EINVAL;
	return 0;
}

static int qcom_iommu_test_malformed_reg(void){
	uint32_t short_reg[]={cpu_to_fdt32(0x4000)};
	fdt source,tree=qcom_iommu_malformed_storage;
	of_node node={0};
	int context,r;
	if((r=qcom_iommu_test_tree(&source))!=0)return r;
	if(fdt_open_into(source,tree,sizeof(qcom_iommu_malformed_storage)))return EIO;
	context=fdt_path_offset(tree,"/apps-smmu/context@4000");
	if(context<0||fdt_setprop(tree,context,"reg",short_reg,sizeof(short_reg)))return EIO;
	node.fdt=&tree,node.node=context;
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

static iommu_domain*qcom_iommu_test_domain_alloc(
	iommu_provider*provider,device*consumer
){
	(void)provider;
	(void)consumer;
	return NULL;
}

static void qcom_iommu_test_domain_free(iommu_domain*domain){(void)domain;}

static int qcom_iommu_test_attach(
	iommu_domain*domain,device*consumer,const iommu_fwspec*specs,unsigned count
){
	(void)domain;
	(void)consumer;
	(void)specs;
	(void)count;
	return ENOTSUP;
}

static int qcom_iommu_test_detach(iommu_domain*domain,device*consumer){
	(void)domain;
	(void)consumer;
	return ENOTSUP;
}

static int qcom_iommu_test_map(
	iommu_domain*domain,uint64_t iova,uint64_t physical,size_t size,unsigned prot
){
	(void)domain;
	(void)iova;
	(void)physical;
	(void)size;
	(void)prot;
	return ENOTSUP;
}

static size_t qcom_iommu_test_unmap(iommu_domain*domain,uint64_t iova,size_t size){
	(void)domain;
	(void)iova;
	(void)size;
	return 0;
}

static const iommu_ops qcom_iommu_test_provider_ops={
	.domain_alloc=qcom_iommu_test_domain_alloc,
	.domain_free=qcom_iommu_test_domain_free,
	.attach_dev=qcom_iommu_test_attach,
	.detach_dev=qcom_iommu_test_detach,
	.map=qcom_iommu_test_map,
	.unmap=qcom_iommu_test_unmap,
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
		.dev=dev,.ops=&qcom_iommu_test_provider_ops,.iommu_cells=1,.private=hw,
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

static int qcom_iommu_selftest(void){
	unsigned passed=0,failed=0;
#define CHECK(expression,message) do{ \
	if((expression)==0){log_info("PASS: %s",message);passed++;} \
	else{log_error("FAIL: %s",message);failed++;} \
}while(0)
	CHECK(qcom_iommu_test_resources(),"raw context ASIDs and translated MMIO ranges");
	CHECK(qcom_iommu_test_malformed_reg(),"truncated context reg is rejected");
	CHECK(qcom_iommu_test_contexts(),"duplicate ASIDs and compatible shared IRQs");
	CHECK(qcom_iommu_test_clocks(),"missing required clocks defer without leaked votes");
	CHECK(qcom_iommu_test_secure_publish(),
		"SCM setup failure releases untransferred memory and blocks publication");
	log_info("=== Qualcomm legacy IOMMU self test: %u passed, %u failed ===",
		passed,failed);
#undef CHECK
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_iommu,"qcom-iommu",
	"Qualcomm legacy IOMMU discovery and secure setup",
	qcom_iommu_selftest,SELFTEST_DEFAULT);
