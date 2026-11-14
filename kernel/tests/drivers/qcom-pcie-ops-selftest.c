// SPDX-License-Identifier: LGPL-3.0-or-later
#include"../../drivers/pci/qcom-dw/qcom-dw-pcie.h"
#include<kernel/core/of.h>
#undef TAG
#define TAG "qcom-pcie-ops-test"
#include<kernel/tests/selftest.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/reset.h>
#include<kernel/power/regulator.h>

typedef struct qcom_ops_fake_clk{
	clk_hw hw;
	clk*handle;
	unsigned prepared,unprepared,enabled,disabled;
	int fail_enable;
	const bool*reset_asserted;
}qcom_ops_fake_clk;

typedef struct qcom_ops_fake_reset{
	reset_controller controller;
	bool asserted;
	unsigned asserts,deasserts;
	int fail_assert;
}qcom_ops_fake_reset;

typedef struct qcom_ops_fake_reg{
	bool enabled;
	unsigned enables,disables;
	int fail_enable;
	int fail_disable;
}qcom_ops_fake_reg;

typedef struct qcom_ops_case{
	const char*name;
	qcom_pcie_ip ip;
	unsigned clocks;
	unsigned resets;
	unsigned supplies;
	unsigned expect_asserts;
	unsigned expect_deasserts;
	unsigned expect_supplies;
	bool clocks_after_post;
}qcom_ops_case;

static const qcom_ops_case qcom_ops_cases[]={
	{"1.0.0",QCOM_PCIE_1_0_0,2,1,1,0,1,1,false},
	{"2.1.0",QCOM_PCIE_2_1_0,2,1,3,1,1,3,true},
	{"2.3.2",QCOM_PCIE_2_3_2,2,1,2,0,0,2,false},
	{"2.4.0",QCOM_PCIE_2_4_0,2,1,0,1,1,0,false},
	{"2.3.3",QCOM_PCIE_2_3_3,2,1,0,1,1,0,false},
	{"2.7.0",QCOM_PCIE_2_7_0,2,1,2,1,1,2,false},
	{"2.9.0",QCOM_PCIE_2_9_0,2,1,0,1,1,0,false},
	{"1.9.0",QCOM_PCIE_1_9_0,2,1,2,1,1,2,false},
	{"1.21.0",QCOM_PCIE_1_21_0,2,1,2,1,1,2,false},
	{"1.34.0",QCOM_PCIE_1_34_0,2,1,2,1,1,2,false},
};

static int qcom_ops_clk_prepare(clk_hw*hw){
	qcom_ops_fake_clk*fake=hw->private;
	fake->prepared++;
	return 0;
}

static void qcom_ops_clk_unprepare(clk_hw*hw){
	qcom_ops_fake_clk*fake=hw->private;
	fake->unprepared++;
}

static int qcom_ops_clk_enable(clk_hw*hw){
	qcom_ops_fake_clk*fake=hw->private;
	if(fake->fail_enable)return EIO;
	if(fake->reset_asserted&&*fake->reset_asserted)return EBUSY;
	fake->enabled++;
	return 0;
}

static void qcom_ops_clk_disable(clk_hw*hw){
	qcom_ops_fake_clk*fake=hw->private;
	fake->disabled++;
}

static const clk_ops qcom_ops_clk_ops={
	.prepare=qcom_ops_clk_prepare,.unprepare=qcom_ops_clk_unprepare,
	.enable=qcom_ops_clk_enable,.disable=qcom_ops_clk_disable,
};

static int qcom_ops_reset_assert(reset_controller*controller,uint32_t id){
	qcom_ops_fake_reset*fake=controller->private;
	(void)id;
	if(fake->fail_assert)return EIO;
	fake->asserts++;
	fake->asserted=true;
	return 0;
}

static int qcom_ops_reset_deassert(reset_controller*controller,uint32_t id){
	qcom_ops_fake_reset*fake=controller->private;
	(void)id;
	fake->deasserts++;
	fake->asserted=false;
	return 0;
}

static const reset_controller_ops qcom_ops_reset_ops={
	.assert_reset=qcom_ops_reset_assert,.deassert_reset=qcom_ops_reset_deassert,
};

static int qcom_ops_reg_enable(regulator_dev*rdev){
	qcom_ops_fake_reg*fake=regulator_get_drvdata(rdev);
	if(fake->fail_enable)return EIO;
	fake->enabled=true;
	fake->enables++;
	return 0;
}

static int qcom_ops_reg_disable(regulator_dev*rdev){
	qcom_ops_fake_reg*fake=regulator_get_drvdata(rdev);
	fake->disables++;
	if(fake->fail_disable)return EIO;
	fake->enabled=false;
	return 0;
}

static const regulator_ops qcom_ops_reg_ops={
	.enable=qcom_ops_reg_enable,.disable=qcom_ops_reg_disable,
};

#define QCOM_OPS_RAILS 3U

typedef struct qcom_ops_fixture{
	device dev;
	qcom_pcie_cfg cfg;
	qcom_pcie*pcie;
	qcom_ops_fake_clk clocks[2];
	qcom_ops_fake_reset reset;
	reset_control reset_control;
	regulator_desc descs[QCOM_OPS_RAILS];
	regulator_dev*rdev[QCOM_OPS_RAILS];
	regulator*rails[QCOM_OPS_RAILS];
	bool clocks_owned[2];
	bool rails_owned[QCOM_OPS_RAILS];
	qcom_ops_fake_reg regs[QCOM_OPS_RAILS];
}qcom_ops_fixture;

static int qcom_ops_fixture_init(qcom_ops_fixture*f,qcom_pcie_ip ip){
	static const char*const rail_names[QCOM_OPS_RAILS]={
		"qcom-pcie-test-vdda","qcom-pcie-test-vddpe","qcom-pcie-test-vddref",
	};
	f->cfg=(qcom_pcie_cfg){.ip=ip};
	f->cfg.assert_resets_on_release=ip==QCOM_PCIE_1_0_0||
		ip==QCOM_PCIE_2_1_0||ip==QCOM_PCIE_2_4_0;
	f->pcie=zalloc(sizeof(*f->pcie));
	if(!f->pcie)return ENOMEM;
	strlcpy(f->dev.id,"qcom-pcie-ops-test",sizeof(f->dev.id));
	f->pcie->dev=&f->dev;
	f->pcie->cfg=&f->cfg;
	f->pcie->parf=zalloc(0x3000);
	f->pcie->parf_size=0x3000;
	f->pcie->dbi=zalloc(0x1000);
	f->pcie->dbi_size=0x1000;
	f->pcie->elbi=zalloc(0x100);
	f->pcie->elbi_size=0x100;
	f->reset.controller=(reset_controller){
		.ops=&qcom_ops_reset_ops,.private=&f->reset,.registered=true,
	};
	f->reset_control=(reset_control){.controller=&f->reset.controller,.id=0};
	for(unsigned i=0;i<ARRAY_SIZE(f->clocks);i++){
		f->clocks[i].hw=(clk_hw){
			.name=i?"qcom-pcie-test-clk1":"qcom-pcie-test-clk0",
			.ops=&qcom_ops_clk_ops,.private=&f->clocks[i],
		};
		f->clocks[i].handle=zalloc(sizeof(*f->clocks[i].handle));
		if(!f->clocks[i].handle)return ENOMEM;
		f->clocks[i].handle->hw=&f->clocks[i].hw;
		f->clocks_owned[i]=true;
	}
	for(unsigned i=0;i<QCOM_OPS_RAILS;i++){
		f->descs[i]=(regulator_desc){.name=rail_names[i],.ops=&qcom_ops_reg_ops};
		regulator_config config={.dev=&f->dev,.driver_data=&f->regs[i]};
		f->rdev[i]=regulator_register(&f->descs[i],&config);
		if(!f->rdev[i])return ENODEV;
		f->rails[i]=regulator_get(NULL,rail_names[i]);
		if(!f->rails[i])return ENODEV;
		f->rails_owned[i]=true;
	}
	return f->pcie->parf&&f->pcie->dbi&&f->pcie->elbi?0:ENOMEM;
}

static void qcom_ops_fixture_release(qcom_ops_fixture*f){
	for(unsigned i=0;i<QCOM_OPS_RAILS;i++){
		if(f->rails_owned[i])regulator_put(f->rails[i]);
		if(f->rdev[i])regulator_unregister(f->rdev[i]);
	}
	for(unsigned i=0;i<ARRAY_SIZE(f->clocks);i++)
		if(f->clocks_owned[i])free(f->clocks[i].handle);
	if(f->pcie){
		free(f->pcie->parf);
		free(f->pcie->dbi);
		free(f->pcie->elbi);
	}
	free(f->pcie);
	memzero(f,sizeof(*f));
}

static int qcom_ops_attach(qcom_ops_fixture*f,const qcom_ops_case*c){
	f->pcie->clock_count=c->clocks;
	for(unsigned i=0;i<c->clocks;i++){
		f->pcie->clocks[i]=f->clocks[i].handle;
		f->clocks_owned[i]=false;
	}
	f->pcie->reset_count=c->resets;
	if(c->resets)f->pcie->resets[0]=&f->reset_control;
	f->pcie->supply_count=c->supplies;
	for(unsigned i=0;i<c->supplies;i++){
		f->pcie->supplies[i]=f->rails[i];
		f->pcie->supply_names[i]="test-rail";
		f->rails_owned[i]=false;
	}
	return 0;
}

static void qcom_pcie_ops_case(const qcom_ops_case*c,unsigned*passed,unsigned*failed){
	qcom_ops_fixture f={0};
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: %s: %s",c->name,what);}}while(0)
	if(qcom_ops_fixture_init(&f,c->ip)){check(false,"builds the resource fixture");qcom_ops_fixture_release(&f);return;}
	qcom_ops_attach(&f,c);
	check(qcom_pcie_enable_resources(f.pcie)==0,"enable_resources succeeds");
	check(f.pcie->resources_enabled,"records enabled resources");
	check(f.reset.asserts==c->expect_asserts,"reset assertion order matches the profile");
	check(f.reset.deasserts==c->expect_deasserts,"reset deassertion order matches the profile");
	check(f.clocks[0].enabled==(c->clocks_after_post?0U:1U),"clock enable point matches the profile");
	for(unsigned i=0;i<c->supplies;i++)
		check(f.regs[i].enabled,"enables the described supply");
	if(c->clocks_after_post){
		check(qcom_pcie_post_init(f.pcie)==0,"post init succeeds");
		check(f.clocks[0].enabled==1,"post init enables the deferred clocks");
	}
	check(qcom_pcie_release(f.pcie)==0,"release unwinds the resources");
	check(!f.pcie->resources_enabled,"clears the enabled resources state");
	check(!f.clocks[0].hw.enable_count&&!f.clocks[0].hw.prepare_count,"unwinds every clock reference");
	if(c->expect_deasserts)check(f.reset.asserted==f.cfg.assert_resets_on_release,
		"release reset state matches the controller profile");
	if(c->ip==QCOM_PCIE_1_21_0){
		clk phy_clock={.hw=&f.clocks[0].hw};

		f.clocks[0].reset_asserted=&f.reset.asserted;
		check(clk_prepare_enable(&phy_clock)==0,
			"PHY AUX clock can start before controller reinitialization");
		check(clk_disable_unprepare_checked(&phy_clock)==0,
			"releases the PHY clock reference");
		check(!phy_clock.hw->prepare_count&&!phy_clock.hw->enable_count,
			"retry leaves balanced clock references");
	}
	for(unsigned i=0;i<c->supplies;i++)check(!f.regs[i].enabled,"disables the described supply");
	qcom_ops_fixture_release(&f);
	#undef check
}

static void qcom_pcie_ops_ltssm(unsigned*passed,unsigned*failed){
	qcom_ops_fixture f={0};
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: ltssm: %s",what);}}while(0)
	for(unsigned i=0;i<2;i++){
		qcom_pcie_ip ip=i?QCOM_PCIE_2_3_2:QCOM_PCIE_2_1_0;
		const char*what=i?"PARF":"ELBI";
		if(qcom_ops_fixture_init(&f,ip)){check(false,"builds the LTSSM fixture");qcom_ops_fixture_release(&f);return;}
		check(qcom_pcie_set_ltssm(f.pcie,true)==0,"enables LTSSM");
		if(i){
			check(mmio_read32(f.pcie->parf+PARF_LTSSM)&PARF_LTSSM_EN,"sets the PARF LTSSM enable");
			check(!mmio_read32(f.pcie->elbi+ELBI_SYS_CTRL),"leaves ELBI unchanged");
		}else{
			check(mmio_read32(f.pcie->elbi+ELBI_SYS_CTRL)&ELBI_SYS_CTRL_LT_ENABLE,"sets the ELBI LTSSM enable");
			check(!mmio_read32(f.pcie->parf+PARF_LTSSM),"leaves PARF unchanged");
		}
		check(qcom_pcie_set_ltssm(f.pcie,false)==0,"disables LTSSM");
		if(i)check(!(mmio_read32(f.pcie->parf+PARF_LTSSM)&PARF_LTSSM_EN),"clears the PARF LTSSM enable");
		else check(!(mmio_read32(f.pcie->elbi+ELBI_SYS_CTRL)&ELBI_SYS_CTRL_LT_ENABLE),"clears the ELBI LTSSM enable");
		qcom_ops_fixture_release(&f);
		(void)what;
	}
	#undef check
}

static void qcom_pcie_ops_failure(unsigned*passed,unsigned*failed){
	qcom_ops_fixture f={0};
	const qcom_ops_case*clocks=&qcom_ops_cases[2];
	const qcom_ops_case*supply=&qcom_ops_cases[5];
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: failure: %s",what);}}while(0)
	if(qcom_ops_fixture_init(&f,QCOM_PCIE_2_3_2)){check(false,"builds the clock failure fixture");qcom_ops_fixture_release(&f);return;}
	qcom_ops_attach(&f,clocks);
	f.clocks[1].fail_enable=1;
	check(qcom_pcie_enable_resources(f.pcie)==EIO,"reports a clock enable failure");
	check(!f.pcie->resources_enabled,"does not claim partially enabled resources");
	check(qcom_pcie_release(f.pcie)==0,"unwinds after a clock enable failure");
	check(!f.clocks[0].hw.enable_count&&!f.clocks[0].hw.prepare_count,"clears the clock references after failure");
	check(!f.regs[0].enabled,"disables supplies after a clock enable failure");
	qcom_ops_fixture_release(&f);
	if(qcom_ops_fixture_init(&f,QCOM_PCIE_2_7_0)){check(false,"builds the supply failure fixture");qcom_ops_fixture_release(&f);return;}
	qcom_ops_attach(&f,supply);
	f.regs[1].fail_enable=1;
	check(qcom_pcie_enable_resources(f.pcie)==EIO,"reports a supply enable failure");
	check(qcom_pcie_release(f.pcie)==0,"unwinds after a supply enable failure");
	check(!f.regs[0].enabled,"disables the supplies enabled before the failure");
	check(!f.clocks[0].hw.enable_count,"leaves no clock references after a supply failure");
	qcom_ops_fixture_release(&f);
	#undef check
}

static void qcom_pcie_ops_release_error(unsigned*passed,unsigned*failed){
	qcom_ops_fixture f={0};
	const qcom_ops_case*supply=&qcom_ops_cases[5];
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: release error: %s",what);}}while(0)
	if(qcom_ops_fixture_init(&f,QCOM_PCIE_2_7_0)){check(false,"builds the release error fixture");qcom_ops_fixture_release(&f);return;}
	qcom_ops_attach(&f,supply);
	check(qcom_pcie_enable_resources(f.pcie)==0,"enables resources before the release error");
	f.regs[1].fail_disable=1;
	check(qcom_pcie_release(f.pcie)==EIO,"reports the first release error");
	check(f.regs[0].disables==1&&!f.regs[0].enabled,
		"keeps unwinding after a regulator disable failure");
	check(!f.clocks[0].hw.enable_count&&!f.clocks[0].hw.prepare_count,
		"still releases clocks after a regulator failure");
	check(!f.reset.asserted,"keeps the reset released after a regulator failure");
	check(f.pcie->clock_count==0&&f.pcie->supply_count==0,
		"releases every resource reference after the failure");
	qcom_ops_fixture_release(&f);
	#undef check
}

typedef struct qcom_ops_fake_phy{
	phy lane;
	phy_configure_opts_pcie config;
	unsigned inits,exits;
	int fail_configure;
	int fail_init;
}qcom_ops_fake_phy;

static int qcom_ops_phy_configure(phy*lane,const void*options){
	qcom_ops_fake_phy*fake=lane->private;
	if(fake->fail_configure)return EIO;
	fake->config=*(const phy_configure_opts_pcie*)options;
	return 0;
}

static int qcom_ops_phy_init(phy*lane){
	qcom_ops_fake_phy*fake=lane->private;
	fake->inits++;
	return fake->fail_init;
}

static int qcom_ops_phy_exit(phy*lane){
	qcom_ops_fake_phy*fake=lane->private;
	fake->exits++;
	return 0;
}

static const phy_ops qcom_ops_phy_ops={
	.configure=qcom_ops_phy_configure,.init=qcom_ops_phy_init,
	.exit_checked=qcom_ops_phy_exit,
};

typedef struct qcom_ops_topology{
	fdt tree;
	uint32_t storage[2048];
	device dev;
	qcom_pcie_cfg cfg;
	qcom_pcie*pcie;
	device phy_dev;
	qcom_ops_fake_phy phy;
	phy*lanes[1];
	phy_provider provider;
}qcom_ops_topology;

static int qcom_ops_topology_init(qcom_ops_topology*t){
	int root,controller,phy_node,node;
	fdt32_t phys=cpu_to_fdt32(1);
	t->tree=t->storage;
	if(fdt_create_empty_tree(t->tree,sizeof(t->storage)))return EIO;
	root=of_path_offset(t->tree,"/");
	if(root<0||fdt_setprop_u32(t->tree,root,"#address-cells",2)||
	   fdt_setprop_u32(t->tree,root,"#size-cells",2))return EIO;
	controller=fdt_add_subnode(t->tree,root,"pcie@0");
	if(controller<0)return EIO;
	if(fdt_setprop_u32(t->tree,controller,"#address-cells",3)||
	   fdt_setprop_u32(t->tree,controller,"#size-cells",2))return EIO;
	phy_node=fdt_add_subnode(t->tree,root,"phy@0");
	if(phy_node<0||
	   fdt_setprop_u32(t->tree,phy_node,"phandle",1)||
	   fdt_setprop_u32(t->tree,phy_node,"#phy-cells",0))return EIO;
	controller=of_path_offset(t->tree,"/pcie@0");
	phy_node=of_path_offset(t->tree,"/phy@0");
	if(controller<0||phy_node<0)return EIO;
	node=fdt_add_subnode(t->tree,controller,"pcie@0");
	if(node<0||fdt_setprop_string(t->tree,node,"device_type","pci")||
	   fdt_setprop(t->tree,node,"phys",&phys,sizeof(phys)))return EIO;
	t->dev=(device){.status=DEVICE_STARTED};
	strlcpy(t->dev.id,"qcom-pcie-topology-test",sizeof(t->dev.id));
	t->dev.of=(of_node){.fdt=&t->tree,.node=controller};
	t->cfg=(qcom_pcie_cfg){.ip=QCOM_PCIE_1_9_0};
	t->pcie=zalloc(sizeof(*t->pcie));
	if(!t->pcie)return ENOMEM;
	t->pcie->dev=&t->dev;
	t->pcie->cfg=&t->cfg;
	t->pcie->num_lanes=2;
	t->phy_dev=(device){.status=DEVICE_STARTED};
	strlcpy(t->phy_dev.id,"qcom-pcie-topology-phy",sizeof(t->phy_dev.id));
	t->phy_dev.of=(of_node){.fdt=&t->tree,.node=phy_node};
	t->phy.lane=(phy){.ops=&qcom_ops_phy_ops,.private=&t->phy,
		.of_node_valid=true,.of_node=phy_node};
	t->lanes[0]=&t->phy.lane;
	t->provider=(phy_provider){.dev=&t->phy_dev,.phys=t->lanes,.count=1};
	return phy_provider_register(&t->provider);
}

static void qcom_ops_topology_release(qcom_ops_topology*t){
	(void)phy_provider_unregister(&t->provider);
	free(t->pcie);
	memzero(t,sizeof(*t));
}

static void qcom_pcie_ops_port_rollback(unsigned*passed,unsigned*failed){
	qcom_ops_topology*t=zalloc(sizeof(*t));
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: port rollback: %s",what);}}while(0)
	if(!t){check(false,"allocates the topology fixture");return;}
	if(qcom_ops_topology_init(t)){check(false,"builds the topology fixture");qcom_ops_topology_release(t);free(t);return;}
	t->phy.fail_configure=1;
	check(qcom_pcie_parse_ports(t->pcie)!=0,"reports a PHY configure failure");
	check(t->pcie->port_count==0,"does not publish a half configured port");
	check(t->phy.lane.get_count==0,"puts the PHY after a configure failure");
	check(t->provider.active_ops==0,"drops the PHY provider reference");
	t->phy.fail_configure=0;
	t->phy.fail_init=1;
	check(qcom_pcie_parse_ports(t->pcie)!=0,"reports a PHY init failure");
	check(t->pcie->port_count==0,"does not publish a half initialized port");
	check(t->phy.lane.get_count==0&&t->phy.lane.init_count==0,
		"puts the uninitialized PHY after an init failure");
	check(t->provider.active_ops==0,"drops the provider reference after an init failure");
	qcom_ops_topology_release(t);
	free(t);
	#undef check
}

static int qcom_pcie_ops_selftest(void){
	unsigned passed=0,failed=0;
	for(unsigned i=0;i<ARRAY_SIZE(qcom_ops_cases);i++)
		qcom_pcie_ops_case(&qcom_ops_cases[i],&passed,&failed);
	qcom_pcie_ops_ltssm(&passed,&failed);
	qcom_pcie_ops_failure(&passed,&failed);
	qcom_pcie_ops_release_error(&passed,&failed);
	qcom_pcie_ops_port_rollback(&passed,&failed);
	log_info("qcom-pcie-ops self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(qcom_pcie_ops,"qcom-pcie-ops","Qualcomm PCIe legacy controller operations",qcom_pcie_ops_selftest,SELFTEST_ALLOW_ENODEV);
