/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../../drivers/soc/phy/qcom/qcom-snps-eusb2.h"
#include<errno.h>
#include<string.h>
#include<stdlib.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/driver.h>
#include<kernel/tests/selftest.h>

struct eusb_reg_fixture{
	unsigned index;
	unsigned log[8];
	unsigned*count;
	bool enabled;
	int voltage;
	int fail_enable;
};

static int eusb_reg_enable(regulator_dev*rdev){
	struct eusb_reg_fixture*f=regulator_get_drvdata(rdev);
	f->log[(*f->count)++]=f->index;
	if(f->fail_enable)return f->fail_enable;
	f->enabled=true;
	return 0;
}

static int eusb_reg_disable(regulator_dev*rdev){
	struct eusb_reg_fixture*f=regulator_get_drvdata(rdev);
	f->log[(*f->count)++]=f->index;
	f->enabled=false;
	return 0;
}

static int eusb_reg_get_voltage(regulator_dev*rdev){
	struct eusb_reg_fixture*f=regulator_get_drvdata(rdev);
	return f->voltage;
}

static int eusb_reg_set_voltage(regulator_dev*rdev,unsigned selector){
	struct eusb_reg_fixture*f=regulator_get_drvdata(rdev);
	f->voltage=(int)selector;
	return 0;
}

static const regulator_ops eusb_reg_ops={
	.enable=eusb_reg_enable,
	.disable=eusb_reg_disable,
	.get_voltage_sel=eusb_reg_get_voltage,
	.set_voltage_sel=eusb_reg_set_voltage,
};

static void lookup_check(unsigned*passed,unsigned*failed,bool ok,const char*what){
	if(ok)(*passed)++;
	else{
		(*failed)++;
		log_error("FAIL: %s",what);
	}
}

static __attribute__((noinline)) void qcom_eusb2_lookup_test(unsigned*passed,unsigned*failed){
	uint64_t*storage=zalloc(4096);
	fdt tree=storage;
	device rep_dev={.status=DEVICE_STARTED};
	device main_dev={.status=DEVICE_STARTED};
	device vendor_dev={.status=DEVICE_STARTED};
	device none_dev={.status=DEVICE_STARTED};
	device deferred_dev={.status=DEVICE_STARTED};
	phy lane={0};
	phy*missing;
	phy*lanes[1]={&lane};
	phy_provider provider;
	qcom_snps_eusb2 hsphy;
	int rep,main,vendor,none,deferred,r;
	bool ok;
	if(!storage){
		lookup_check(passed,failed,false,"allocate the lookup fixture");
		return;
	}
	if(fdt_create_empty_tree(tree,4096)){
		lookup_check(passed,failed,false,"create the repeater lookup fixture");
		free(storage);
		return;
	}
	rep=fdt_add_subnode(tree,0,"repeater");
	main=fdt_add_subnode(tree,0,"main-consumer");
	vendor=fdt_add_subnode(tree,0,"vendor-consumer");
	none=fdt_add_subnode(tree,0,"no-consumer");
	deferred=fdt_add_subnode(tree,0,"deferred-consumer");
	rep=of_path_offset(tree,"/repeater");
	ok=rep>=0&&fdt_setprop_u32(tree,rep,"phandle",0x14)==0&&
		fdt_setprop_u32(tree,rep,"#phy-cells",0)==0;
	main=of_path_offset(tree,"/main-consumer");
	ok=ok&&main>=0&&fdt_setprop_u32(tree,main,"phys",0x14)==0;
	vendor=of_path_offset(tree,"/vendor-consumer");
	ok=ok&&vendor>=0&&fdt_setprop_u32(tree,vendor,"usb-repeater",0x14)==0;
	deferred=of_path_offset(tree,"/deferred-consumer");
	ok=ok&&deferred>=0&&fdt_setprop_u32(tree,deferred,"phys",0x99)==0;
	rep=of_path_offset(tree,"/repeater");
	main=of_path_offset(tree,"/main-consumer");
	vendor=of_path_offset(tree,"/vendor-consumer");
	none=of_path_offset(tree,"/no-consumer");
	deferred=of_path_offset(tree,"/deferred-consumer");
	ok=ok&&rep>=0&&main>=0&&vendor>=0&&none>=0&&deferred>=0;
	lookup_check(passed,failed,ok,
		"describe mainline and vendor repeater references");
	if(!ok){
		free(storage);
		return;
	}
	strlcpy(rep_dev.id,"lookup-repeater",sizeof(rep_dev.id));
	rep_dev.of=(of_node){.fdt=&tree,.node=rep};
	lane=(phy){.dev=&rep_dev,.of_node_valid=true,.of_node=rep};
	provider=(phy_provider){.dev=&rep_dev,.phys=lanes,.count=1};
	lookup_check(passed,failed,!phy_provider_register(&provider),
		"register the lookup repeater provider");
	main_dev.of=(of_node){.fdt=&tree,.node=main};
	vendor_dev.of=(of_node){.fdt=&tree,.node=vendor};
	none_dev.of=(of_node){.fdt=&tree,.node=none};
	deferred_dev.of=(of_node){.fdt=&tree,.node=deferred};
	hsphy=(qcom_snps_eusb2){.dev=&main_dev};
	ok=qcom_snps_eusb2_get_repeater(&hsphy)==0&&hsphy.repeater==&lane;
	lookup_check(passed,failed,ok,"resolve the mainline phys property");
	if(hsphy.repeater)(void)phy_put_checked(hsphy.repeater);
	hsphy=(qcom_snps_eusb2){.dev=&vendor_dev};
	ok=qcom_snps_eusb2_get_repeater(&hsphy)==0&&hsphy.repeater==&lane;
	lookup_check(passed,failed,ok,"normalize the vendor usb-repeater property");
	if(hsphy.repeater)(void)phy_put_checked(hsphy.repeater);
	hsphy=(qcom_snps_eusb2){.dev=&none_dev};
	lookup_check(passed,failed,
		qcom_snps_eusb2_get_repeater(&hsphy)==0&&!hsphy.repeater,
		"leave an absent repeater unset");
	hsphy=(qcom_snps_eusb2){.dev=&deferred_dev};
	r=qcom_snps_eusb2_get_repeater(&hsphy);
	lookup_check(passed,failed,r==EPROBE_DEFER&&!hsphy.repeater,
		"distinguish a deferred repeater from an absent one");
	if(provider.registered)(void)phy_provider_unregister(&provider);
	vendor_dev.probe_running=true;
	spinlock_init(&vendor_dev.lock);
	errno=0;
	missing=phy_get_fixed(&vendor_dev,"usb-repeater",0,0);
	lookup_check(passed,failed,!missing&&errno==EPROBE_DEFER&&
		vendor_dev.defer_reason&&!strcmp(vendor_dev.defer_reason,"usb-repeater")&&
		of_node_get_fdt(&vendor_dev.defer_node)==tree&&vendor_dev.defer_node.node==rep,
		"retain the missing vendor repeater as the probe supplier");
	vendor_dev.probe_running=false;
	main_dev.probe_running=true;
	spinlock_init(&main_dev.lock);
	errno=0;
	missing=phy_get(&main_dev,NULL);
	lookup_check(passed,failed,!missing&&errno==EPROBE_DEFER&&
		main_dev.defer_reason&&!strcmp(main_dev.defer_reason,"phys")&&
		main_dev.defer_node.node==rep,
		"retain the missing mainline PHY as the probe supplier");
	main_dev.probe_running=false;
	free(storage);
}

struct eusb_repeater_fixture{
	unsigned calls;
	phy_mode mode;
	int error;
};

static int eusb_repeater_set_mode(phy*lane,phy_mode mode,unsigned submode){
	struct eusb_repeater_fixture*f=lane?lane->private:NULL;
	(void)submode;
	if(!f)return EINVAL;
	f->calls++;
	f->mode=mode;
	return f->error;
}

static const phy_ops eusb_repeater_ops={
	.set_mode=eusb_repeater_set_mode,
};

static __attribute__((noinline)) void qcom_eusb2_mode_test(unsigned*passed,unsigned*failed){
	struct eusb_repeater_fixture rptr_fixture={0};
	device rptr_dev={.status=DEVICE_STARTED};
	phy rptr_lane={.dev=&rptr_dev,.ops=&eusb_repeater_ops,.private=&rptr_fixture};
	phy*rptr_lanes[1]={&rptr_lane};
	phy_provider rptr_provider={.dev=&rptr_dev,.phys=rptr_lanes,.count=1};
	qcom_snps_eusb2 phy={0};
	phy.lane.private=&phy;
	phy.repeater=NULL;
	phy.repeater_initialized=false;
	phy.mode=PHY_MODE_INVALID;
	lookup_check(passed,failed,phy_provider_register(&rptr_provider)==0,
		"register a RAM-only eUSB2 repeater");
	phy.repeater=&rptr_lane;
	lookup_check(passed,failed,qcom_snps_eusb2_set_mode(&phy.lane,PHY_MODE_USB_HOST,0)==0&&
		rptr_fixture.calls==1&&rptr_fixture.mode==PHY_MODE_USB_HOST&&
		phy.mode==PHY_MODE_USB_HOST,
		"propagate the eUSB2 mode to the repeater before initialization");
	rptr_fixture.error=EIO;
	lookup_check(passed,failed,qcom_snps_eusb2_set_mode(&phy.lane,PHY_MODE_USB_DEVICE,0)==EIO&&
		rptr_fixture.calls==2&&rptr_fixture.mode==PHY_MODE_USB_DEVICE&&
		phy.mode==PHY_MODE_USB_HOST,
		"keep the eUSB2 mode when the repeater rejects a change");
	rptr_fixture.error=0;
	lookup_check(passed,failed,qcom_snps_eusb2_set_mode(&phy.lane,PHY_MODE_INVALID,0)==ENOTSUP&&
		rptr_fixture.calls==2,
		"reject an invalid eUSB2 mode before reaching the repeater");
	phy.repeater=NULL;
	lookup_check(passed,failed,qcom_snps_eusb2_set_mode(&phy.lane,PHY_MODE_USB_DEVICE,0)==0&&
		phy.mode==PHY_MODE_USB_DEVICE,
		"set the eUSB2 mode without a repeater");
	lookup_check(passed,failed,phy_provider_unregister(&rptr_provider)==0,
		"unregister the RAM-only eUSB2 repeater");
}

static int qcom_eusb2_selftest(void){
	uint32_t registers[0x140/sizeof(uint32_t)]={0};
	uint32_t eud=0;
	regulator_desc descs[2]={0};
	regulator_config configs[2]={0};
	regulator_dev*rdevs[2]={0};
	device reg_dev={0};
	regulator*regs[2]={0};
	struct eusb_reg_fixture fixtures[2]={0};
	const qcom_snps_eusb2_variant*v1=NULL,*legacy=NULL;
	device_mem eud_mem={.base=(uint64_t)(uintptr_t)&eud,.length=sizeof(eud)};
	clk_fixed_rate ref_fixed;
	clk_hw*ref_hw;
	clk ref={0};
	qcom_snps_eusb2 phy={0},short_phy={0};
	const driver*driver;
	of_match*v1_match=NULL,*legacy_match=NULL;
	unsigned log_count=0,passed=0,failed=0;
	#define check(c,w) do{ \
		if(c){ \
			passed++; \
			log_debug("pass: %s",w); \
		}else{ \
			failed++; \
			log_error("FAIL: %s",w); \
		} \
	}while(0)
	driver=driver_find_by_compatible("qcom,sm8650-snps-eusb2-phy",sizeof("qcom,sm8650-snps-eusb2-phy")-1,&v1_match);
	qcom_eusb2_lookup_test(&passed,&failed);
	check(driver&&driver_find_by_compatible(
		"qcom,usb-snps-eusb2-phy",sizeof("qcom,usb-snps-eusb2-phy")-1,&legacy_match
	)==driver&&v1_match&&legacy_match&&v1_match->data!=legacy_match->data,
		"bind the legacy eUSB2 compatible separately");
	v1=v1_match?v1_match->data:NULL;
	legacy=legacy_match?legacy_match->data:NULL;
	check(v1&&legacy&&!v1->legacy&&legacy->legacy,"describe the legacy eUSB2 variant");
	for(unsigned i=0;i<2;i++){
		fixtures[i].index=i;
		fixtures[i].count=&log_count;
		descs[i]=(regulator_desc){
			.name=i?"qcom-eusb2-test-vdda12":"qcom-eusb2-test-vdd",
			.ops=&eusb_reg_ops,.n_voltages=2,.min_uV=1800000,.uV_step=100000,
		};
		configs[i]=(regulator_config){.dev=&reg_dev,.driver_data=&fixtures[i]};
		rdevs[i]=regulator_register(&descs[i],&configs[i]);
		regs[i]=rdevs[i]?regulator_get(NULL,descs[i].name):NULL;
	}
	check(rdevs[0]&&rdevs[1]&&regs[0]&&regs[1],"register both eUSB2 supplies");
	phy=(qcom_snps_eusb2){
		.data=legacy,.base=(uint8_t*)registers,.length=sizeof(registers),
		.vregs={regs[0],regs[1]},.eud_detect=&eud_mem,
		.voltage_min=1800000,.voltage_max=1900000,
	};
	check(qcom_snps_eusb2_power(&phy,true)==0,"power the legacy eUSB2 rails");
	check(log_count==2&&fixtures[0].log[0]==0&&fixtures[1].log[1]==1,
		"enable both legacy eUSB2 rails in order");
	check((eud&BIT(0))&&phy.enabled_vregs==3,
		"set EUD_DETECT after powering the legacy eUSB2 rails");
	phy.initialized=true;
	check(qcom_snps_eusb2_cleanup(&phy)==0,"clean up the initialized eUSB2 PHY");
	check(log_count==4&&fixtures[1].log[2]==1&&fixtures[0].log[3]==0&&
		!phy.enabled_vregs&&!phy.initialized,
		"disable both legacy eUSB2 rails in reverse order");
	check(!(eud&BIT(0)),"clear EUD_DETECT before unwinding the eUSB2 supplies");
	fixtures[0].enabled=fixtures[1].enabled=false;
	fixtures[1].fail_enable=EIO;
	log_count=0;
	check(qcom_snps_eusb2_power(&phy,true)==EIO&&log_count==3&&
		fixtures[0].log[0]==0&&fixtures[1].log[1]==1&&fixtures[0].log[2]==0&&
		!fixtures[0].enabled&&!fixtures[1].enabled&&!phy.enabled_vregs,
		"unwind the first eUSB2 rail when the second fails");
	fixtures[1].fail_enable=0;
	for(unsigned i=0;i<ARRAY_SIZE(registers);i++)registers[i]=0;
	ref_hw=clk_fixed_rate_init(&ref_fixed,"qcom-eusb2-test-ref",19200000);
	ref.hw=ref_hw;
	phy=(qcom_snps_eusb2){
		.data=legacy,.base=(uint8_t*)registers,.length=sizeof(registers),.ref_clk=&ref,
	};
	check(qcom_snps_eusb2_hw_init(&phy)==0&&
		(registers[0x058/sizeof(uint32_t)]&(0x7fU<<1))==(1U<<1),
		"select the legacy eUSB2 PLL CPBIAS setting");
	for(unsigned i=0;i<ARRAY_SIZE(registers);i++)registers[i]=0;
	phy.data=v1;
	check(qcom_snps_eusb2_hw_init(&phy)==0&&
		!(registers[0x058/sizeof(uint32_t)]&(0x7fU<<1)),
		"keep the mainline eUSB2 PLL CPBIAS setting");
	short_phy=(qcom_snps_eusb2){
		.data=legacy,.base=(uint8_t*)registers,.length=0x60,.ref_clk=&ref,
	};
	check(qcom_snps_eusb2_hw_init(&short_phy)==EFAULT,
		"reject an eUSB2 register window shorter than the layout");
	qcom_eusb2_mode_test(&passed,&failed);
	for(unsigned i=0;i<2;i++){
		if(regs[i])regulator_put(regs[i]);
		if(rdevs[i])regulator_unregister(rdevs[i]);
	}
	log_info("=== Qualcomm eUSB2 PHY self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_eusb2,"qcom-eusb2","Qualcomm eUSB2 PHY self test",qcom_eusb2_selftest,SELFTEST_DEFAULT);
