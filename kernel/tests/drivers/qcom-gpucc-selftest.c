/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../../drivers/soc/clock/qcom/qcom-gcc/core/qcom-gcc-private.h"
#include<kernel/core/of.h>
#include<kernel/tests/selftest.h>

struct supply_state{
	unsigned selector,enables,disables;
	bool fail_set,fail_enable,fail_release;
};

static int supply_get(regulator_dev*rdev){
	struct supply_state*s=regulator_get_drvdata(rdev);
	return (int)s->selector;
}

static int supply_set(regulator_dev*rdev,unsigned selector){
	struct supply_state*s=regulator_get_drvdata(rdev);
	if(s->fail_set||(s->fail_release&&selector<192U))return EIO;
	s->selector=selector;
	return 0;
}

static int supply_enable(regulator_dev*rdev){
	struct supply_state*s=regulator_get_drvdata(rdev);
	if(s->fail_enable)return EIO;
	s->enables++;
	return 0;
}

static int supply_disable(regulator_dev*rdev){
	struct supply_state*s=regulator_get_drvdata(rdev);
	s->disables++;
	return 0;
}

static __attribute__((noinline)) int supply_rollback_test(void){
	static const regulator_ops ops={.get_voltage_sel=supply_get,.set_voltage_sel=supply_set,
		.enable=supply_enable,.disable=supply_disable};
	regulator_desc desc[]={{.name="gpucc-floor-first",.ops=&ops,.n_voltages=512,.min_uV=1,.uV_step=1},
		{.name="gpucc-floor-second",.ops=&ops,.n_voltages=512,.min_uV=1,.uV_step=1}};
	struct supply_state states[2]={0};
	device providers[2]={0};
	regulator_dev*rdevs[2]={0};
	regulator*peer=NULL;
	qcom_gcc_data data={0};
	uint32_t regs[1]={0};
	device_mem resource={.base=(uintptr_t)regs,.length=sizeof(regs)};
	const qcom_gcc_profile profile={.compatible="qcom,supply-test",.num_banks=1};
	const qcom_gcc_profile*profiles[]={&profile};
	const qcom_gcc_supply supplies[]={{"gpucc-floor-missing",193},
		{"gpucc-floor-first",193},{"gpucc-floor-second",193}};
	const qcom_gcc_profile_group group={.profiles=profiles,.count=1,
		.supplies=supplies,.num_supplies=ARRAY_SIZE(supplies)};
	of_match match={"qcom,supply-test",&group},*found=NULL;
	device dev={.data=&data,.res=&resource,.of={.match=&match}};
	char blob[512];
	fdt tree=blob;
	const driver*drv=NULL;
	int r=EIO;
	if(fdt_create_empty_tree(tree,sizeof(blob))||
		fdt_setprop_string(tree,0,"compatible","qcom,sm8750-gpucc"))goto out;
	if(!(drv=driver_find_by_node(tree,0,&found)))goto out;
	for(unsigned i=0;i<2;i++){
		regulator_config config={.dev=&providers[i],.driver_data=&states[i]};
		if(!(rdevs[i]=regulator_register(&desc[i],&config)))goto out;
	}
	if(!(peer=regulator_get(NULL,desc[0].name))||regulator_set_voltage(peer,129,INT_MAX))goto out;
	states[1].fail_set=true;
	if(drv->probe(&dev)!=EIO||data.num_supplies||data.banks||
		regulator_get_voltage(peer)!=129||states[0].enables!=states[0].disables)goto out;
	states[1].fail_set=false,states[1].fail_enable=true;
	if(drv->probe(&dev)!=EIO||data.num_supplies||data.banks||
		regulator_get_voltage(peer)!=129||states[1].selector||states[1].disables)goto out;
	states[1].fail_release=true;
	if(drv->probe(&dev)!=EIO||!data.probe_cleanup_pending||!dev.remove_pending||
		data.num_supplies!=2||states[1].selector!=192)goto out;
	states[1].fail_release=false;
	if(drv->remove(&dev)||data.num_supplies||data.banks||data.probe_cleanup_pending||
		regulator_get_voltage(peer)!=129||states[0].enables!=states[0].disables)goto out;
	states[0].fail_release=true;
	unsigned disabled=states[0].disables;
	if(drv->probe(&dev)!=EIO||data.num_supplies!=1||data.supplies[0].enabled||
		states[0].disables!=disabled+1||regulator_get_voltage(peer)!=193)goto out;
	states[0].fail_release=false;
	if(drv->remove(&dev)||states[0].disables!=disabled+1||regulator_get_voltage(peer)!=129)goto out;
	states[1].fail_enable=false;
	if(drv->probe(&dev)||data.num_supplies!=2||drv->remove(&dev)||data.num_supplies||
		regulator_get_voltage(peer)!=129||states[0].enables!=states[0].disables)goto out;
	r=0;
out:
	states[0].fail_set=states[0].fail_release=states[1].fail_set=states[1].fail_release=false;
	if(data.banks&&drv&&drv->remove(&dev))r=EIO;
	regulator_put(peer);
	for(unsigned i=0;i<2;i++)if(rdevs[i]&&regulator_unregister(rdevs[i]))r=EIO;
	return r;
}

struct rcg_parent_state{
	uint64_t rate;
	bool running;
	int error;
};

struct rcg_fixture{
	uint32_t regs[16];
	qcom_gcc_data data;
	qcom_gcc_clock clocks[3];
	struct rcg_parent_state parents[2];
	unsigned updates;
};

static int rcg_parent_enable(clk_hw*hw){
	struct rcg_parent_state*parent=hw->private;
	if(parent->error)return parent->error;
	parent->running=true;
	return 0;
}

static void rcg_parent_disable(clk_hw*hw){
	struct rcg_parent_state*parent=hw->private;
	parent->running=false;
}

static uint64_t rcg_parent_rate(clk_hw*hw,uint64_t rate){
	struct rcg_parent_state*parent=hw->private;
	(void)rate;
	return parent->rate;
}

static int rcg_hardware_read(void*arg,uint32_t reg,uint32_t*value){
	struct rcg_fixture*f=arg;
	if(!reg){
		uint32_t cmd=mmio_read32(f->regs),cfg=mmio_read32(f->regs+1);
		unsigned source=(cfg&QCOM_RCG_CFG_SRC_SEL_MASK)>>8;
		if((cmd&QCOM_RCG_CMD_UPDATE)&&source<2U&&f->parents[source].running){
			mmio_write32(f->regs,cmd&~QCOM_RCG_CMD_UPDATE);
			f->updates++;
		}
	}
	*value=mmio_read32((uint8_t*)f->regs+reg);
	return 0;
}

static __attribute__((noinline)) int rcg_running_parent_test(void){
	static const qcom_gcc_parent_desc parents[]={
		{.internal=1,.input=-1,.config=0},
		{.internal=2,.input=-1,.config=1},
	};
	static const qcom_gcc_rate rate={500000000U,1U,1U,0U,0U};
	static const qcom_gcc_clock_desc desc={.name="rcg-parent-test",.type=QCOM_CLK_RCG2,
		.flags=QCOM_CLK_RCG_SHARED,.width=5,.parent_count=2,.rate_count=1};
	static const qcom_gcc_profile profile={.parents=parents,.num_parents=2,
		.rates=&rate,.num_rates=1,.num_clocks=3};
	static const clk_ops ops={.enable=rcg_parent_enable,.disable=rcg_parent_disable,
		.recalc_rate=rcg_parent_rate};
	struct rcg_fixture*f=zalloc(sizeof(*f));
	clk_hw*parent_hws[2];
	clk*parent_handles[2]={0};
	qcom_gcc_bank bank;
	device dev={0};
	clk root;
	int r=EIO;
	if(!f)return ENOMEM;
	bank=(qcom_gcc_bank){.base=(uint8_t*)f->regs,.size=sizeof(f->regs),
		.read=rcg_hardware_read,.context=f};
	f->data=(qcom_gcc_data){.dev=&dev,.profile=&profile,.clocks=f->clocks,.banks=&bank,.num_banks=1};
	spinlock_init(&f->data.lock);
	for(unsigned i=0;i<2;i++){
		f->parents[i].rate=i?500000000U:19200000U;
		f->clocks[i+1].hw=(clk_hw){.ops=&ops,.private=&f->parents[i]};
		parent_hws[i]=&f->clocks[i+1].hw;
	}
	f->clocks[0]=(qcom_gcc_clock){.owner=&f->data,.desc=&desc,
		.parent_hws=parent_hws,.parent_handles=parent_handles};
	f->clocks[0].hw=(clk_hw){.ops=qcom_clock_ops(QCOM_CLK_RCG2),
		.private=&f->clocks[0],.parents=parent_hws,.num_parents=2};
	root=(clk){.hw=&f->clocks[0].hw};
	/* The model refuses an update while the selected source is stopped. */
	f->regs[0]=QCOM_RCG_CMD_UPDATE;
	if(qcom_rcg_wait_update(&f->clocks[0])!=ETIMEDOUT||f->updates)goto out;
	f->regs[0]=0;
	/* Registration runs every source, so the update that parks the root completes. */
	if(qcom_rcg_initialize(&f->clocks[0])||!f->clocks[0].parked||f->updates!=1U||f->regs[0]||f->regs[1])goto out;
	if(f->parents[0].running||f->parents[1].running)goto out;
	/* A parked root writes nothing until it is enabled; the update then holds its source. */
	if(clk_prepare_enable(&root)||f->clocks[0].parked||f->updates!=2U||!f->parents[0].running)goto out;
	f->parents[1].error=EIO;
	if(clk_set_rate(&root,500000000U)!=EIO||f->regs[0]||f->regs[1]||f->updates!=2U)goto out;
	f->parents[1].error=0;
	if(clk_set_rate(&root,500000000U)||f->updates!=4U)goto out;
	if(!f->parents[1].running||f->parents[0].running)goto out;
	if(clk_set_parent(&root,parent_hws[0])||!f->parents[0].running||f->parents[1].running)goto out;
	if(parent_hws[0]->enable_count!=1U||parent_hws[1]->enable_count)goto out;
	r=0;
out:
	clk_disable_unprepare(&root);
	for(unsigned i=0;i<2;i++)
		if(parent_hws[i]->enable_count||parent_hws[i]->prepare_count)r=EIO;
	free(f);
	return r;
}

static __attribute__((noinline)) int optional_domain_supply_test(void){
	const qcom_gcc_gdsc_desc gdsc={.name="gpucc-optional-gx",
		.supply="gpucc-optional",.pwrsts=QCOM_GDSC_PWRSTS_OFF|QCOM_GDSC_PWRSTS_ON,
		.parent=-1};
	const qcom_gcc_profile profile={.compatible="qcom,optional-domain-test",.num_banks=1,
		.gdscs=&gdsc,.num_gdscs=1};
	const qcom_gcc_profile*profiles[]={&profile};
	const qcom_gcc_profile_group group={.profiles=profiles,.count=1};
	of_match match={profile.compatible,&group},*found=NULL;
	qcom_gcc_data data={0};
	uint32_t regs[1]={0};
	device_mem resource={.base=(uintptr_t)regs,.length=sizeof(regs)};
	device dev={.data=&data,.res=&resource,.of={.match=&match}};
	device provider={0};
	regulator_desc rail={.name="gpucc-optional"};
	regulator_dev*rdev=NULL;
	char blob[1024];
	fdt tree=blob;
	const driver*drv=NULL;
	int node,r=EIO;
	/* The controller registers its handoff check under its device name. */
	strlcpy(dev.id,"gpucc-optional-domain",sizeof(dev.id));
	if(fdt_create_empty_tree(tree,sizeof(blob))||
		fdt_setprop_string(tree,0,"compatible","qcom,sc8280xp-gpucc"))goto out;
	dev.of.fdt=&tree,dev.of.node=0;
	drv=driver_find_by_node(tree,0,&found);
	if(!drv)goto out;
	if(drv->probe(&dev)||!data.domain_provider.registered||data.domains[0].supply||
		drv->remove(&dev)||data.banks)goto out;
	node=fdt_add_subnode(tree,0,"regulator");
	if(node<0||
		fdt_setprop_u32(tree,node,"phandle",1U)||
		fdt_setprop_u32(tree,0,"gpucc-optional-supply",1U))goto out;
	if(drv->probe(&dev)!=EPROBE_DEFER||data.banks||data.domain_provider.registered)goto out;
	provider.of.fdt=&tree,provider.of.node=of_path_offset(tree,"/regulator");
	regulator_config config={.dev=&provider};
	rdev=regulator_register(&rail,&config);
	if(!rdev)goto out;
	if(drv->probe(&dev)||!data.domains[0].supply||
		drv->remove(&dev)||data.banks)goto out;
	r=0;
out:
	if(data.banks&&drv&&drv->remove(&dev))r=EIO;
	if(rdev&&regulator_unregister(rdev))r=EIO;
	return r;
}

static int qcom_gpucc_selftest(void){
	static const unsigned ids[]={0U,2U,4U,6U,7U,8U,10U,11U,12U,15U,17U,18U,19U,20U,21U,22U,23U,24U};
	const qcom_gcc_profile*mainline=qcom_gcc_find_profile(&qcom_gcc_sm8750_gpu_profiles,"qcom,sm8750-gpucc");
	const qcom_gcc_profile*downstream=qcom_gcc_find_profile(&qcom_gcc_sm8750_gpu_profiles,"qcom,sun-gpucc");
	qcom_gcc_bank bank={.size=0x9800U};
	qcom_gcc_data data={.banks=&bank,.num_banks=1U};
	unsigned passed=0,failed=0;
	int error;
	#define check(condition,name) do{if(condition){passed++;log_debug("pass: %s",name);}else{failed++;log_error("FAIL: %s",name);}}while(0)
	check(mainline&&downstream,"resolve both SM8750 GPUCC bindings");
	check(!rcg_running_parent_test(),"hold the new RCG parent through updates and transfer live references");
	check(!supply_rollback_test(),"controller probe failures release rail votes or retain cleanup for retry");
	check(!optional_domain_supply_test(),
		"GDSC rails release failed probes and retry when their provider registers");
	if(!mainline||!downstream)return EIO;
	check(mainline->num_gdscs==1U&&downstream->num_gdscs==3U,
		"mainline exposes CX; downstream retains SMMU and GMU child domains");
	check(mainline->clocks==downstream->clocks&&mainline->resets==downstream->resets,
		"share GPUCC register and reset data without renumbering IDs");
	bank.base=zalloc(bank.size);
	if(!bank.base)return ENOMEM;
	data.profile=mainline;
	check(!qcom_gcc_validate(&data),"validate mainline GPUCC register ranges");
	data.profile=downstream;
	check(!qcom_gcc_validate(&data),"validate downstream GPUCC register ranges");
	for(unsigned index=0;index<ARRAY_SIZE(ids);index++){
		unsigned id=ids[index];
		check(id<mainline->num_clocks&&mainline->clocks[id].name,
			"preserve each supported GPUCC clock ID");
	}
	check(!mainline->clocks[1U].name&&!mainline->clocks[5U].name,
		"critical always-on GPU clocks stay outside consumer gates");
	check(mainline->clocks[17U].reg==0x7000U&&mainline->clocks[4U].reg==0x90d4U,
		"use GPU SMMU and GMU clock registers from SM8750 data");
	data.reset=(reset_controller){.private=&data};
	for(unsigned id=0;id<mainline->num_resets;id++){
		const qcom_gcc_reset_desc*reset=&mainline->resets[id];
		if(!reset->valid)continue;
		*(uint32_t*)(bank.base+reset->reg)=BIT(8);
		error=qcom_reset_ops.assert_reset(&data.reset,id);
		check(!error&&(*(uint32_t*)(bank.base+reset->reg)==(BIT(8)|BIT(0))),
			"GPUCC reset assertion preserves unrelated bits");
		error=qcom_reset_ops.deassert_reset(&data.reset,id);
		check(!error&&(*(uint32_t*)(bank.base+reset->reg)==BIT(8)),
			"GPUCC reset deassertion preserves unrelated bits");
	}
	check(qcom_reset_ops.assert_reset(&data.reset,3U)==ENOTSUP,
		"reject an unimplemented GPUCC reset ID");
	bank.size=0x9000U;
	check(qcom_gcc_validate(&data)==ERANGE,"reject a truncated GPUCC MMIO window");
	log_info("=== Qualcomm GPUCC self test: %u passed, %u failed ===",passed,failed);
	#undef check
	free(bank.base);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_gpucc,"qcom-gpucc","SM8750 GPU clock binding self test",qcom_gpucc_selftest,SELFTEST_DEFAULT);
