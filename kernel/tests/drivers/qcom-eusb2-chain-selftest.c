/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "qcom-eusb2-chain-test"
#include"../../drivers/soc/phy/qcom/qcom-eusb2-repeater.h"
#include"../../drivers/soc/phy/qcom/qcom-m31-eusb2.h"
#include"../../drivers/soc/phy/qcom/qcom-snps-eusb2.h"
#include<errno.h>
#include<string.h>
#include<stdlib.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>

#define SNPS_REG_SIZE 0x140U
#define M31_REG_SIZE 0x1b0U
#define TEST_TREE_SIZE 8192U

enum rep_event{
	REP_INIT,
	REP_EXIT,
	REP_MODE,
};

typedef struct fake_rep{
	device dev;
	phy lane;
	phy*lanes[1];
	phy_provider provider;
	enum rep_event events[16];
	unsigned event_count;
	unsigned init_count;
	unsigned exit_count;
	unsigned mode_count;
	int init_error;
	int exit_error;
	int mode_error;
	bool fail_exit_once;
	bool mark_pending;
	phy_mode mode;
}fake_rep;

typedef struct fake_rail{
	bool enabled;
	bool fail;
	unsigned enables;
	unsigned disables;
}fake_rail;

typedef struct fake_clk{
	clk_hw hw;
	clk clk;
	unsigned prepares;
	unsigned unprepares;
	int prepare_error;
}fake_clk;

typedef struct fake_reset{
	reset_controller controller;
	reset_control control;
	unsigned asserts;
	unsigned deasserts;
	int assert_error;
	int deassert_error;
}fake_reset;

typedef struct chain_test{
	device snps_dev;
	device m31_dev;
	device rail_dev;
	device clk_dev;
	device reset_dev;
	device rep_dev;
	uint32_t snps_regs[SNPS_REG_SIZE/sizeof(uint32_t)];
	uint32_t m31_regs[M31_REG_SIZE/sizeof(uint32_t)];
	regulator_desc rail_desc[2];
	regulator_config rail_config[2];
	regulator_dev*rail_rdev[2];
	regulator*rail[2];
	fake_rail rail_state[2];
	fake_clk clock;
	fake_reset reset;
	fake_rep rep;
	const qcom_snps_eusb2_variant*snps_data;
	const qcom_m31_data*m31_data;
}chain_test;

static unsigned passed,failed;

static void check(bool ok,const char*what){
	if(ok)passed++;
	else{
		failed++;
		log_error("FAIL: %s",what);
	}
}

static void record(fake_rep*rep,enum rep_event event){
	if(rep->event_count<ARRAY_SIZE(rep->events))
		rep->events[rep->event_count++]=event;
}

static int rep_init(phy*lane){
	fake_rep*rep=lane->private;
	rep->init_count++;
	record(rep,REP_INIT);
	if(rep->mark_pending)(void)phy_mark_cleanup_pending(lane,PHY_CLEANUP_INIT);
	return rep->init_error;
}

static int rep_exit(phy*lane){
	fake_rep*rep=lane->private;
	int r;
	rep->exit_count++;
	record(rep,REP_EXIT);
	if(!(r=rep->exit_error))return 0;
	if(rep->fail_exit_once){
		rep->exit_error=0;
		rep->fail_exit_once=false;
	}
	return r;
}

static int rep_set_mode(phy*lane,phy_mode mode,unsigned submode){
	fake_rep*rep=lane->private;
	(void)submode;
	rep->mode_count++;
	rep->mode=mode;
	record(rep,REP_MODE);
	return rep->mode_error;
}

static const phy_ops rep_ops={
	.init=rep_init,
	.exit_checked=rep_exit,
	.set_mode=rep_set_mode,
};

static int rail_enable(regulator_dev*rdev){
	fake_rail*rail=regulator_get_drvdata(rdev);
	rail->enables++;
	if(rail->fail)return EIO;
	rail->enabled=true;
	return 0;
}

static int rail_disable(regulator_dev*rdev){
	fake_rail*rail=regulator_get_drvdata(rdev);
	rail->disables++;
	rail->enabled=false;
	return 0;
}

static const regulator_ops rail_ops={
	.enable=rail_enable,
	.disable=rail_disable,
};

static int fake_clk_prepare(clk_hw*hw){
	fake_clk*clock=hw->private;
	clock->prepares++;
	return clock->prepare_error;
}

static void fake_clk_unprepare(clk_hw*hw){
	fake_clk*clock=hw->private;
	clock->unprepares++;
}

static uint64_t fake_clk_rate(clk_hw*hw,uint64_t parent){
	(void)hw;
	(void)parent;
	return 19200000;
}

static const clk_ops fake_clk_ops={
	.prepare=fake_clk_prepare,
	.unprepare=fake_clk_unprepare,
	.recalc_rate=fake_clk_rate,
};

static int reset_assert(reset_controller*controller,uint32_t id){
	fake_reset*reset=controller->private;
	(void)id;
	reset->asserts++;
	return reset->assert_error;
}

static int reset_deassert(reset_controller*controller,uint32_t id){
	fake_reset*reset=controller->private;
	(void)id;
	reset->deasserts++;
	return reset->deassert_error;
}

static const reset_controller_ops reset_ops={
	.assert_reset=reset_assert,
	.deassert_reset=reset_deassert,
};

static int rep_register(fake_rep*rep){
	rep->dev.status=DEVICE_STARTED;
	strlcpy(rep->dev.id,"chain-repeater",sizeof(rep->dev.id));
	rep->lane=(phy){.dev=&rep->dev,.ops=&rep_ops,.private=rep};
	rep->lanes[0]=&rep->lane;
	rep->provider=(phy_provider){
		.dev=&rep->dev,.phys=rep->lanes,.count=1,.cells=0,
	};
	return phy_provider_register(&rep->provider);
}

static void rep_release(fake_rep*rep){
	rep->init_error=rep->exit_error=rep->mode_error=0;
	rep->mark_pending=false;
	rep->fail_exit_once=false;
	if(phy_cleanup_pending(&rep->lane,PHY_CLEANUP_INIT))
		(void)phy_exit_checked(&rep->lane);
	if(rep->provider.registered)
		(void)phy_provider_unregister(&rep->provider);
}

static int chain_setup(chain_test*test){
	of_match*match=NULL;
	const driver*driver;
	memset(test,0,sizeof(*test));
	test->snps_dev.status=DEVICE_STARTED;
	test->m31_dev.status=DEVICE_STARTED;
	test->rail_dev.status=DEVICE_STARTED;
	test->clk_dev.status=DEVICE_STARTED;
	test->reset_dev.status=DEVICE_STARTED;
	test->rep_dev.status=DEVICE_STARTED;
	strlcpy(test->snps_dev.id,"chain-snps",sizeof(test->snps_dev.id));
	strlcpy(test->m31_dev.id,"chain-m31",sizeof(test->m31_dev.id));
	strlcpy(test->rail_dev.id,"chain-rails",sizeof(test->rail_dev.id));
	strlcpy(test->clk_dev.id,"chain-clock",sizeof(test->clk_dev.id));
	strlcpy(test->reset_dev.id,"chain-reset",sizeof(test->reset_dev.id));
	strlcpy(test->rep_dev.id,"chain-repeater",sizeof(test->rep_dev.id));
	driver=driver_find_by_compatible("qcom,sm8650-snps-eusb2-phy",
		(int)strlen("qcom,sm8650-snps-eusb2-phy"),&match);
	if(!driver||!match)return ENODEV;
	test->snps_data=match->data;
	driver=driver_find_by_compatible("qcom,sm8750-m31-eusb2-phy",
		(int)strlen("qcom,sm8750-m31-eusb2-phy"),&match);
	if(!driver||!match)return ENODEV;
	test->m31_data=match->data;
	for(unsigned i=0;i<2;i++){
		test->rail_desc[i]=(regulator_desc){
			.name=i?"chain-vdda12":"chain-vdd",.ops=&rail_ops,
			.n_voltages=1,.fixed_uV=1800000,
		};
		test->rail_config[i]=(regulator_config){
			.dev=&test->rail_dev,.driver_data=&test->rail_state[i],
		};
		test->rail_rdev[i]=regulator_register(
			&test->rail_desc[i],&test->rail_config[i]);
		if(!test->rail_rdev[i])goto fail;
		test->rail[i]=regulator_get(NULL,test->rail_desc[i].name);
		if(!test->rail[i])goto fail;
	}
	test->clock.hw=(clk_hw){
		.name="chain-ref",.ops=&fake_clk_ops,.private=&test->clock,
	};
	test->clock.clk=(clk){.hw=&test->clock.hw};
	test->reset.controller=(reset_controller){
		.dev=&test->reset_dev,.ops=&reset_ops,.count=1,
		.private=&test->reset,
	};
	if(reset_controller_register(&test->reset.controller))goto fail;
	test->reset.control=(reset_control){
		.controller=&test->reset.controller,.id=0,
	};
	test->rep.dev=test->rep_dev;
	if(rep_register(&test->rep))goto fail;
	return 0;
fail:
	return EIO;
}

static void chain_teardown(chain_test*test){
	rep_release(&test->rep);
	if(test->reset.controller.registered)
		(void)reset_controller_unregister(&test->reset.controller);
	for(unsigned i=0;i<2;i++){
		if(test->rail[i]){
			regulator_put(test->rail[i]);
			test->rail[i]=NULL;
		}
		if(test->rail_rdev[i]){
			regulator_unregister(test->rail_rdev[i]);
			test->rail_rdev[i]=NULL;
		}
	}
}

static void reset_state(chain_test*test){
	memset(test->snps_regs,0,sizeof(test->snps_regs));
	memset(test->m31_regs,0,sizeof(test->m31_regs));
	for(unsigned i=0;i<2;i++){
		test->rail_state[i].enabled=false;
		test->rail_state[i].enables=0;
		test->rail_state[i].disables=0;
	}
	test->clock.prepares=0;
	test->clock.unprepares=0;
	test->clock.prepare_error=0;
	test->reset.asserts=0;
	test->reset.deasserts=0;
	test->reset.assert_error=0;
	test->reset.deassert_error=0;
	test->rep.event_count=0;
	test->rep.init_count=0;
	test->rep.exit_count=0;
	test->rep.mode_count=0;
	test->rep.init_error=0;
	test->rep.exit_error=0;
	test->rep.mode_error=0;
	test->rep.fail_exit_once=false;
	test->rep.mark_pending=false;
	test->rep.mode=PHY_MODE_INVALID;
}

static void snps_setup(chain_test*test,qcom_snps_eusb2*hsphy,bool repeater){
	*hsphy=(qcom_snps_eusb2){
		.dev=&test->snps_dev,.data=test->snps_data,
		.base=(uint8_t*)test->snps_regs,.length=sizeof(test->snps_regs),
		.ref_clk=&test->clock.clk,.reset=&test->reset.control,
		.repeater=repeater?&test->rep.lane:NULL,
	};
	for(unsigned i=0;i<2;i++)hsphy->vregs[i]=test->rail[i];
	hsphy->lane=(phy){.dev=&test->snps_dev,.private=hsphy};
}

static void m31_setup(chain_test*test,qcom_m31_eusb2*m31,bool repeater){
	*m31=(qcom_m31_eusb2){
		.dev=&test->m31_dev,.data=test->m31_data,
		.base=(uint8_t*)test->m31_regs,.length=sizeof(test->m31_regs),
		.ref_clk=&test->clock.clk,.reset=&test->reset.control,
		.repeater=repeater?&test->rep.lane:NULL,
	};
	for(unsigned i=0;i<2;i++)m31->vregs[i]=test->rail[i];
	m31->lane=(phy){.dev=&test->m31_dev,.private=m31};
}

static void test_snps_chain(chain_test*test){
	qcom_snps_eusb2 phy;
	bool ok;
	reset_state(test);
	snps_setup(test,&phy,true);
	ok=qcom_snps_eusb2_set_mode(&phy.lane,PHY_MODE_USB_HOST,0)==0&&
		test->rep.mode_count==1&&test->rep.mode==PHY_MODE_USB_HOST;
	check(ok,"pass the controller role to the repeater before init");
	ok=qcom_snps_eusb2_init(&phy.lane)==0&&phy.initialized&&
		test->rep.init_count==1&&test->rep.mode_count==2&&
		test->rep.event_count==3&&test->rep.events[0]==REP_MODE&&
		test->rep.events[1]==REP_INIT&&test->rep.events[2]==REP_MODE&&
		test->clock.prepares==1&&test->reset.asserts==1&&
		test->reset.deasserts==1&&test->rail_state[0].enabled&&
		test->rail_state[1].enabled;
	check(ok,"init the repeater after power and reapply the stored role");
	ok=qcom_snps_eusb2_set_mode(&phy.lane,PHY_MODE_USB_DEVICE,0)==0&&
		test->rep.mode_count==3&&test->rep.mode==PHY_MODE_USB_DEVICE;
	check(ok,"propagate a role change while initialized");
	ok=qcom_snps_eusb2_cleanup(&phy)==0&&!phy.initialized&&
		test->rep.exit_count==1&&test->clock.unprepares==1&&
		test->rail_state[0].disables==1&&test->rail_state[1].disables==1&&
		!test->rail_state[0].enabled&&!test->rail_state[1].enabled;
	check(ok,"unwind the repeater, clock and rails in reverse order");

	reset_state(test);
	snps_setup(test,&phy,false);
	ok=qcom_snps_eusb2_set_mode(&phy.lane,PHY_MODE_USB_HOST,0)==0&&
		qcom_snps_eusb2_init(&phy.lane)==0&&phy.initialized&&
		phy.mode==PHY_MODE_USB_HOST&&test->rep.init_count==0&&
		test->rep.mode_count==0;
	check(ok,"allow a high-speed core without a USB3 repeater");
	check(qcom_snps_eusb2_cleanup(&phy)==0,
		"clean up a PHY without a repeater");

	reset_state(test);
	snps_setup(test,&phy,true);
	test->rep.init_error=EIO;
	ok=qcom_snps_eusb2_init(&phy.lane)==EIO&&!phy.initialized&&
		test->rep.exit_count==0&&!test->rep.provider.active_ops&&
		test->rail_state[0].disables==1&&test->rail_state[1].disables==1;
	check(ok,"disable power when repeater init fails without cleanup work");

	reset_state(test);
	snps_setup(test,&phy,true);
	test->rep.mark_pending=true;
	test->rep.init_error=EIO;
	test->rep.exit_error=EIO;
	ok=qcom_snps_eusb2_init(&phy.lane)==EIO&&
		phy_cleanup_pending(&test->rep.lane,PHY_CLEANUP_INIT)&&
		test->rail_state[0].enabled&&test->rail_state[1].enabled;
	check(ok,"retain a failed repeater cleanup for retry");
	test->rep.exit_error=0;
	ok=qcom_snps_eusb2_cleanup(&phy)==0&&
		!phy_cleanup_pending(&test->rep.lane,PHY_CLEANUP_INIT)&&
		!test->rail_state[0].enabled&&!test->rail_state[1].enabled;
	check(ok,"complete the retained cleanup on retry");
	test->rep.mark_pending=false;
	test->rep.init_error=0;
	check(qcom_snps_eusb2_init(&phy.lane)==0&&phy.initialized,
		"retry init after the retained cleanup succeeds");
	(void)qcom_snps_eusb2_cleanup(&phy);

	reset_state(test);
	snps_setup(test,&phy,true);
	ok=qcom_snps_eusb2_set_mode(&phy.lane,PHY_MODE_USB_HOST,0)==0;
	test->rep.mode_error=EIO;
	ok=ok&&qcom_snps_eusb2_init(&phy.lane)==EIO&&!phy.initialized&&
		test->rep.exit_count==1&&test->rep.init_count==1;
	check(ok,"fail init when the repeater rejects the stored role");

	reset_state(test);
	snps_setup(test,&phy,true);
	test->clock.prepare_error=EIO;
	ok=qcom_snps_eusb2_init(&phy.lane)==EIO&&test->rep.exit_count==1&&
		!test->rep.provider.active_ops&&
		test->rail_state[0].disables==1&&test->rail_state[1].disables==1;
	check(ok,"unwind the repeater when the reference clock fails");

	reset_state(test);
	snps_setup(test,&phy,true);
	test->reset.assert_error=EIO;
	ok=qcom_snps_eusb2_init(&phy.lane)==EIO&&test->rep.exit_count==1&&
		test->clock.unprepares==1&&!test->rep.provider.active_ops;
	check(ok,"unwind the clock and repeater when reset assert fails");

	reset_state(test);
	snps_setup(test,&phy,true);
	test->reset.deassert_error=EIO;
	ok=qcom_snps_eusb2_init(&phy.lane)==EIO&&test->rep.exit_count==1&&
		test->clock.unprepares==1&&!test->rep.provider.active_ops;
	check(ok,"unwind the clock and repeater when reset deassert fails");

	reset_state(test);
	snps_setup(test,&phy,true);
	phy.length=0x60;
	ok=qcom_snps_eusb2_init(&phy.lane)==EFAULT&&
		test->rep.exit_count==1&&test->clock.unprepares==1&&
		!test->rep.provider.active_ops;
	check(ok,"unwind every resource when register programming fails");

	reset_state(test);
	snps_setup(test,&phy,true);
	test->rep.init_error=EBUSY;
	ok=qcom_snps_eusb2_set_mode(&phy.lane,PHY_MODE_USB_HOST,0)==0&&
		qcom_snps_eusb2_init(&phy.lane)==EBUSY;
	check(ok,"propagate a deferred repeater init failure");
}

static void test_m31_chain(chain_test*test){
	qcom_m31_eusb2 m31;
	bool ok;
	reset_state(test);
	m31_setup(test,&m31,true);
	ok=qcom_m31_eusb2_set_mode(&m31.lane,PHY_MODE_USB_HOST,0)==0&&
		test->rep.mode_count==1&&test->rep.mode==PHY_MODE_USB_HOST;
	check(ok,"pass the M31 role to the repeater before init");
	ok=qcom_m31_eusb2_init(&m31.lane)==0&&m31.initialized&&
		test->rep.init_count==1&&test->rep.mode_count==2&&
		test->rep.events[0]==REP_MODE&&test->rep.events[1]==REP_INIT&&
		test->rep.events[2]==REP_MODE&&test->clock.prepares==1&&
		test->reset.asserts==1&&test->reset.deasserts==1;
	check(ok,"init the M31 repeater and reapply the stored role");
	ok=qcom_m31_eusb2_set_mode(&m31.lane,PHY_MODE_USB_DEVICE,0)==0&&
		test->rep.mode_count==3&&test->rep.mode==PHY_MODE_USB_DEVICE;
	check(ok,"propagate an M31 role change");
	ok=qcom_m31_eusb2_cleanup(&m31)==0&&!m31.initialized&&
		test->rep.exit_count==1&&test->clock.unprepares==1&&
		!test->rail_state[0].enabled&&!test->rail_state[1].enabled;
	check(ok,"unwind the M31 chain");

	reset_state(test);
	m31_setup(test,&m31,false);
	ok=qcom_m31_eusb2_set_mode(&m31.lane,PHY_MODE_USB_HOST,0)==0&&
		qcom_m31_eusb2_init(&m31.lane)==0&&m31.initialized&&
		test->rep.init_count==0&&test->rep.mode_count==0;
	check(ok,"allow M31 without a repeater");
	check(qcom_m31_eusb2_cleanup(&m31)==0,"clean up M31 without a repeater");

	reset_state(test);
	m31_setup(test,&m31,true);
	test->rep.mark_pending=true;
	test->rep.init_error=EIO;
	test->rep.exit_error=EIO;
	ok=qcom_m31_eusb2_init(&m31.lane)==EIO&&
		phy_cleanup_pending(&test->rep.lane,PHY_CLEANUP_INIT)&&
		test->rail_state[0].enabled&&test->rail_state[1].enabled;
	check(ok,"retain the M31 repeater cleanup for retry");
	test->rep.exit_error=0;
	ok=qcom_m31_eusb2_cleanup(&m31)==0&&
		!phy_cleanup_pending(&test->rep.lane,PHY_CLEANUP_INIT)&&
		!test->rail_state[0].enabled&&!test->rail_state[1].enabled;
	check(ok,"finish the M31 retained cleanup");

	reset_state(test);
	m31_setup(test,&m31,true);
	ok=qcom_m31_eusb2_set_mode(&m31.lane,PHY_MODE_USB_HOST,0)==0;
	test->rep.mode_error=EIO;
	ok=ok&&qcom_m31_eusb2_init(&m31.lane)==EIO&&!m31.initialized&&
		test->rep.exit_count==1;
	check(ok,"fail M31 init when the repeater rejects the role");

	reset_state(test);
	m31_setup(test,&m31,true);
	test->clock.prepare_error=EIO;
	ok=qcom_m31_eusb2_init(&m31.lane)==EIO&&test->rep.exit_count==1&&
		!test->rep.provider.active_ops;
	check(ok,"unwind the M31 repeater when the clock fails");

	reset_state(test);
	m31_setup(test,&m31,true);
	test->reset.assert_error=EIO;
	ok=qcom_m31_eusb2_init(&m31.lane)==EIO&&test->rep.exit_count==1&&
		test->clock.unprepares==1&&!test->rep.provider.active_ops;
	check(ok,"unwind M31 after a failed reset assert");

	reset_state(test);
	m31_setup(test,&m31,true);
	test->reset.deassert_error=EIO;
	ok=qcom_m31_eusb2_init(&m31.lane)==EIO&&test->rep.exit_count==1&&
		test->clock.unprepares==1&&!test->rep.provider.active_ops;
	check(ok,"unwind M31 after a failed reset deassert");

	reset_state(test);
	m31_setup(test,&m31,true);
	m31.length=0x100;
	ok=qcom_m31_eusb2_init(&m31.lane)==EFAULT&&test->rep.exit_count==1&&
		test->clock.unprepares==1&&!test->rep.provider.active_ops;
	check(ok,"unwind M31 when register programming fails");

	reset_state(test);
	m31_setup(test,&m31,true);
	test->rep.init_error=EPROBE_DEFER;
	ok=qcom_m31_eusb2_init(&m31.lane)==EPROBE_DEFER&&!m31.initialized;
	check(ok,"propagate a deferred M31 repeater init failure");
}

static int add_compat(fdt tree,const char*name,const char*first,const char*second){
	int node=fdt_add_subnode(tree,0,name);
	char list[256];
	size_t a,b;
	if(node<0)return node;
	if(!second){
		if(fdt_setprop_string(tree,node,"compatible",first)<0)return -FDT_ERR_NOSPACE;
		return node;
	}
	a=strlen(first)+1;
	b=strlen(second)+1;
	if(a+b>sizeof(list))return -FDT_ERR_NOSPACE;
	memcpy(list,first,strlen(first)+1);
	memcpy(list+strlen(first)+1,second,strlen(second)+1);
	if(fdt_setprop(tree,node,"compatible",list,a+b)<0)return -FDT_ERR_NOSPACE;
	return node;
}

static void test_fallbacks(void){
	uint64_t*storage=zalloc(TEST_TREE_SIZE);
	fdt tree=storage;
	of_match*match=NULL,*base=NULL;
	const driver*m31=driver_find_by_id("qcom-m31-eusb2");
	const driver*snps=driver_find_by_id("qcom-snps-eusb2");
	const driver*m31_base=driver_find_by_compatible(
		"qcom,sm8750-m31-eusb2-phy",
		(int)strlen("qcom,sm8750-m31-eusb2-phy"),&base);
	const void*m31_data=base?base->data:NULL;
	int node;
	bool ok=storage&&!fdt_create_empty_tree(tree,TEST_TREE_SIZE)&&
		m31&&snps&&m31_base;
	check(ok,"create the fallback fixture");
	if(!ok){
		free(storage);
		return;
	}
	node=add_compat(tree,"m31-glymur","qcom,glymur-m31-eusb2-phy",
		"qcom,sm8750-m31-eusb2-phy");
	ok=node>=0&&driver_find_by_node(tree,node,&match)==m31&&match&&
		match->data==m31_data;
	check(ok&&!driver_find_by_compatible("qcom,glymur-m31-eusb2-phy",
		(int)strlen("qcom,glymur-m31-eusb2-phy"),NULL),
		"fall back from Glymur to the SM8750 M31 PHY");
	node=add_compat(tree,"m31-kaanapali","qcom,kaanapali-m31-eusb2-phy",
		"qcom,sm8750-m31-eusb2-phy");
	ok=node>=0&&driver_find_by_node(tree,node,&match)==m31&&match&&
		match->data==m31_data;
	check(ok&&!driver_find_by_compatible("qcom,kaanapali-m31-eusb2-phy",
		(int)strlen("qcom,kaanapali-m31-eusb2-phy"),NULL),
		"fall back from Kaanapali to the SM8750 M31 PHY");
	node=add_compat(tree,"snps-hamoa","qcom,x1e80100-snps-eusb2-phy",
		"qcom,sm8550-snps-eusb2-phy");
	ok=node>=0&&driver_find_by_node(tree,node,&match)==snps&&match;
	check(ok&&!driver_find_by_compatible("qcom,x1e80100-snps-eusb2-phy",
		(int)strlen("qcom,x1e80100-snps-eusb2-phy"),NULL),
		"fall back from Hamoa to the SM8550 SNPS PHY");
	node=add_compat(tree,"snps-milos","qcom,milos-snps-eusb2-phy",
		"qcom,sm8550-snps-eusb2-phy");
	ok=node>=0&&driver_find_by_node(tree,node,&match)==snps&&match;
	check(ok&&!driver_find_by_compatible("qcom,milos-snps-eusb2-phy",
		(int)strlen("qcom,milos-snps-eusb2-phy"),NULL),
		"fall back from Milos to the SM8550 SNPS PHY");
	node=add_compat(tree,"snps-sm8650","qcom,sm8650-snps-eusb2-phy",
		"qcom,sm8550-snps-eusb2-phy");
	ok=node>=0&&driver_find_by_node(tree,node,&match)==snps&&match;
	check(ok,"match the SM8650 SNPS PHY before its fallback");
	node=add_compat(tree,"m31-base","qcom,sm8750-m31-eusb2-phy",NULL);
	ok=node>=0&&driver_find_by_node(tree,node,&match)==m31_base&&match&&
		match->data==m31_data;
	check(ok,"match the SM8750 M31 PHY directly");
	free(storage);
}

static bool match_data_distinct(of_match*matches[5]){
	for(unsigned i=0;i<5;i++)
		for(unsigned j=i+1;j<5;j++)
			if(!matches[i]||!matches[j]||matches[i]->data==matches[j]->data)
				return false;
	return true;
}

static void test_identification(void){
	static const char*const pmic[]={
		"qcom,pm8550b-eusb2-repeater",
		"qcom,pmiv0104-eusb2-repeater",
		"qcom,smb2360-eusb2-repeater",
		"qcom,smb2370-eusb2-repeater",
		"qcom,pmic-eusb2-repeater",
	};
	of_match*matches[5]={0};
	const driver*qcom=NULL,*nxp=NULL,*dioo=NULL;
	bool ok=true;
	for(unsigned i=0;i<ARRAY_SIZE(pmic);i++){
		const driver*driver=driver_find_by_compatible(
			pmic[i],(int)strlen(pmic[i]),&matches[i]);
		if(!driver||strcmp(driver->id,"qcom-eusb2-repeater")!=0)ok=false;
		if(!qcom)qcom=driver;
		else if(qcom!=driver)ok=false;
	}
	check(ok&&match_data_distinct(matches),
		"identify each PMIC eUSB2 repeater with its own table");
	of_match*legacy=NULL,*ptn=NULL;
	nxp=driver_find_by_compatible("nxp,eusb2-repeater",
		(int)strlen("nxp,eusb2-repeater"),&legacy);
	ok=driver_find_by_compatible("nxp,ptn3222",
		(int)strlen("nxp,ptn3222"),&ptn)==nxp&&
		legacy&&ptn&&legacy->data!=ptn->data;
	check(ok&&nxp&&strcmp(nxp->id,"nxp-eusb2-repeater")==0,
		"identify both NXP repeater bindings separately");
	of_match*dio=NULL;
	dioo=driver_find_by_compatible("dioo,dio36600",
		(int)strlen("dioo,dio36600"),&dio);
	check(dioo&&strcmp(dioo->id,"dio36600")==0&&dio&&!dio->data&&
		dioo!=nxp&&dioo!=qcom,
		"identify the I2C repeater without misbinding it as NXP");
	check(driver_find_by_compatible("qcom,sm8550-snps-eusb2-phy",
			(int)strlen("qcom,sm8550-snps-eusb2-phy"),NULL)&&
		driver_find_by_compatible("qcom,sm8750-m31-eusb2-phy",
			(int)strlen("qcom,sm8750-m31-eusb2-phy"),NULL)&&
		driver_find_by_compatible("qcom,sm8550-snps-eusb2-phy",
			(int)strlen("qcom,sm8550-snps-eusb2-phy"),NULL)!=
			driver_find_by_compatible("qcom,sm8750-m31-eusb2-phy",
				(int)strlen("qcom,sm8750-m31-eusb2-phy"),NULL),
		"keep the SNPS and M31 controllers distinct");
}

typedef struct spmi_fixture{
	uint16_t address[32];
	uint8_t value[32];
	unsigned count;
}spmi_fixture;

static int spmi_fixture_write(
	spmi_controller*controller,uint8_t opcode,uint8_t sid,
	uint16_t address,const uint8_t*buffer,size_t length
){
	spmi_fixture*fixture=controller->private;
	(void)opcode;
	(void)sid;
	for(size_t i=0;i<length&&fixture->count<ARRAY_SIZE(fixture->address);i++){
		fixture->address[fixture->count]=address+i;
		fixture->value[fixture->count]=buffer[i];
		fixture->count++;
	}
	return 0;
}

static int spmi_fixture_read(
	spmi_controller*controller,uint8_t opcode,uint8_t sid,
	uint16_t address,uint8_t*buffer,size_t length
){
	(void)controller;
	(void)opcode;
	(void)sid;
	(void)address;
	memset(buffer,0,length);
	return 0;
}

static const spmi_controller_ops spmi_fixture_ops={
	.write=spmi_fixture_write,
	.read=spmi_fixture_read,
};

static void tuning_setup(
	device*dev,qcom_eusb2_repeater*rptr,spmi_controller*controller,
	spmi_fixture*fixture,fdt*tree,int node
){
	memset(fixture,0,sizeof(*fixture));
	*controller=(spmi_controller){
		.ops=&spmi_fixture_ops,.private=fixture,.max_transfer=8,
		.registered=true,
	};
	*dev=(device){.status=DEVICE_STARTED};
	strlcpy(dev->id,"chain-tuning",sizeof(dev->id));
	dev->of=(of_node){.fdt=tree,.node=node};
	*rptr=(qcom_eusb2_repeater){
		.dev=dev,.spmi={.controller=controller,.sid=0},.base=0x100,
	};
}

static void test_tuning(void){
	uint64_t*storage=zalloc(TEST_TREE_SIZE);
	fdt tree=storage;
	device dev;
	spmi_controller controller;
	spmi_fixture fixture;
	qcom_eusb2_repeater rptr;
	uint32_t pairs[]={
		cpu_to_fdt32(0x40),cpu_to_fdt32(0x06),
		cpu_to_fdt32(0x22),cpu_to_fdt32(0x07),
	};
	uint32_t host[]={cpu_to_fdt32(0x03),cpu_to_fdt32(0x0a)};
	uint32_t odd[]={
		cpu_to_fdt32(0x40),cpu_to_fdt32(0x06),cpu_to_fdt32(0x22),
	};
	uint32_t wide[]={cpu_to_fdt32(0x100),cpu_to_fdt32(0x06)};
	uint32_t overflow[]={cpu_to_fdt32(0x01),cpu_to_fdt32(0x10000)};
	uint8_t preem=0x12,disc=0x34,amp=0x56,fsdif=0x78;
	int node,missing;
	bool ok;
	check(storage&&!fdt_create_empty_tree(tree,TEST_TREE_SIZE),
		"create the tuning fixture");
	if(!storage)return;
	node=fdt_add_subnode(tree,0,"valid");
	ok=node>=0&&
		fdt_setprop(tree,node,"qcom,tune-usb2-preem",&preem,1)==0&&
		fdt_setprop(tree,node,"qcom,tune-usb2-disc-thres",&disc,1)==0&&
		fdt_setprop(tree,node,"qcom,tune-usb2-amplitude",&amp,1)==0&&
		fdt_setprop(tree,node,"qcom,tune-res-fsdif",&fsdif,1)==0&&
		fdt_setprop_u32(tree,node,"qcom,squelch-detector-bp",1000)==0;
	check(ok,"describe valid repeater tuning properties");
	if(!ok){
		free(storage);
		return;
	}
	tuning_setup(&dev,&rptr,&controller,&fixture,&tree,node);
	ok=qcom_eusb2_read_tuning(&rptr)==0&&fixture.count==5&&
		fixture.address[0]==0x157&&fixture.value[0]==preem&&
		fixture.address[1]==0x153&&fixture.value[1]==disc&&
		fixture.address[2]==0x151&&fixture.value[2]==amp&&
		fixture.address[3]==0x152&&fixture.value[3]==fsdif&&
		fixture.address[4]==0x154&&fixture.value[4]==7;
	check(ok,"apply preem, threshold, amplitude, fsdif and squelch");
	missing=fdt_add_subnode(tree,0,"missing");
	tuning_setup(&dev,&rptr,&controller,&fixture,&tree,missing);
	check(qcom_eusb2_read_tuning(&rptr)==0&&!fixture.count,
		"leave tuning at the table defaults when properties are absent");

	node=fdt_add_subnode(tree,0,"bad-squelch");
	ok=node>=0&&fdt_setprop_u32(tree,node,"qcom,squelch-detector-bp",2000)==0;
	tuning_setup(&dev,&rptr,&controller,&fixture,&tree,node);
	check(ok&&qcom_eusb2_read_tuning(&rptr)==EINVAL,
		"reject an unsupported squelch detector value");
	node=fdt_add_subnode(tree,0,"bad-u8");
	ok=node>=0&&fdt_setprop(tree,node,"qcom,tune-usb2-preem",NULL,0)==0;
	tuning_setup(&dev,&rptr,&controller,&fixture,&tree,node);
	check(ok&&qcom_eusb2_read_tuning(&rptr)==EINVAL,
		"reject a malformed u8 tuning property");

	node=fdt_add_subnode(tree,0,"override");
	ok=node>=0&&fdt_setprop(tree,node,"qcom,param-override-seq",pairs,
		sizeof(pairs))==0&&fdt_setprop(tree,node,
		"qcom,host-param-override-seq",host,sizeof(host))==0;
	tuning_setup(&dev,&rptr,&controller,&fixture,&tree,node);
	ok=ok&&qcom_eusb2_write_override(&rptr,false)==0&&fixture.count==2&&
		fixture.address[0]==0x106&&fixture.value[0]==0x40&&
		fixture.address[1]==0x107&&fixture.value[1]==0x22;
	check(ok,"write device tuning as value/register pairs");
	memset(&fixture,0,sizeof(fixture));
	controller.private=&fixture;
	ok=qcom_eusb2_write_override(&rptr,true)==0&&fixture.count==1&&
		fixture.address[0]==0x10a&&fixture.value[0]==0x03;
	check(ok,"write host tuning from its own property");

	node=fdt_add_subnode(tree,0,"override-odd");
	ok=node>=0&&fdt_setprop(tree,node,"qcom,param-override-seq",odd,
		sizeof(odd))==0;
	tuning_setup(&dev,&rptr,&controller,&fixture,&tree,node);
	check(ok&&qcom_eusb2_write_override(&rptr,false)==EINVAL,
		"reject an odd override sequence");
	node=fdt_add_subnode(tree,0,"override-wide");
	ok=node>=0&&fdt_setprop(tree,node,"qcom,param-override-seq",wide,
		sizeof(wide))==0;
	tuning_setup(&dev,&rptr,&controller,&fixture,&tree,node);
	check(ok&&qcom_eusb2_write_override(&rptr,false)==EINVAL,
		"reject an override value wider than the register");
	node=fdt_add_subnode(tree,0,"override-overflow");
	ok=node>=0&&fdt_setprop(tree,node,"qcom,param-override-seq",overflow,
		sizeof(overflow))==0;
	tuning_setup(&dev,&rptr,&controller,&fixture,&tree,node);
	check(ok&&qcom_eusb2_write_override(&rptr,false)==EOVERFLOW,
		"reject an override register outside the SPMI address space");
	free(storage);
}

static int qcom_eusb2_chain_selftest(void){
	static chain_test test;
	int r;
	r=chain_setup(&test);
	check(!r,"set up the eUSB2 chain fixture");
	test_fallbacks();
	test_identification();
	test_tuning();
	if(!r){
		test_snps_chain(&test);
		test_m31_chain(&test);
		chain_teardown(&test);
	}
	log_info("=== Qualcomm eUSB2 chain self test: %u passed, %u failed ===",
		passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_eusb2_chain,"qcom-eusb2-chain",
	"Qualcomm eUSB2 repeater chain self test",qcom_eusb2_chain_selftest,
	SELFTEST_DEFAULT);
