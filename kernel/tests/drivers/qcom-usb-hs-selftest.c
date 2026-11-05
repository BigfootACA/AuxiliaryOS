/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm USB HS ULPI PHY self test. */

#define TAG "qcom-usb-hs-selftest"
#include<defines.h>
#include<platform.h>
#include<assert.h>
#include<stdbool.h>
#include<stdint.h>
#include<stddef.h>
#include<string.h>
#include<errno.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/phy.h>
#include<kernel/soc/reset.h>
#include<kernel/power/regulator.h>
#include<kernel/tests/selftest.h>
#include<kernel/usb/ulpi.h>
#include"../../drivers/soc/phy/qcom/qcom-usb-hs.h"

typedef struct hs_ulpi_mock{
	uint8_t registers[256];
	unsigned reads,writes;
}hs_ulpi_mock;

typedef struct hs_clk_state{
	unsigned enables,disables;
	int fail;
}hs_clk_state;

typedef struct hs_reg_state{
	unsigned enables,disables;
	int fail;
}hs_reg_state;

typedef struct hs_reset_state{
	unsigned resets,asserts,deasserts;
}hs_reset_state;

static unsigned passed,failed;

static void check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
}

static int hs_ulpi_read(void*context,uint8_t address){
	hs_ulpi_mock*mock=context;
	mock->reads++;
	return mock->registers[address];
}

static int hs_ulpi_write(void*context,uint8_t address,uint8_t value){
	hs_ulpi_mock*mock=context;
	mock->writes++;
	mock->registers[address]=value;
	return 0;
}

static const ulpi_ops hs_ulpi_ops={
	.read=hs_ulpi_read,
	.write=hs_ulpi_write,
};

static int hs_clk_enable(clk_hw*hw){
	hs_clk_state*state=hw?hw->private:NULL;
	if(!state)return EINVAL;
	if(state->fail)return state->fail;
	state->enables++;
	return 0;
}

static void hs_clk_disable(clk_hw*hw){
	hs_clk_state*state=hw?hw->private:NULL;
	if(state)state->disables++;
}

static const clk_ops hs_clk_ops={.enable=hs_clk_enable,.disable=hs_clk_disable};

static int hs_reg_enable(regulator_dev*rdev){
	hs_reg_state*state=regulator_get_drvdata(rdev);
	if(!state)return EINVAL;
	if(state->fail)return state->fail;
	state->enables++;
	return 0;
}

static int hs_reg_disable(regulator_dev*rdev){
	hs_reg_state*state=regulator_get_drvdata(rdev);
	if(!state)return EINVAL;
	state->disables++;
	return 0;
}

static int hs_reg_set_mode(regulator_dev*rdev,unsigned mode){
	hs_reg_state*state=regulator_get_drvdata(rdev);
	(void)mode;
	return state?0:EINVAL;
}

static unsigned hs_reg_optimum_mode(
	regulator_dev*rdev,int input_uV,int output_uV,int load_uA
){
	(void)rdev;
	(void)input_uV;
	(void)output_uV;
	(void)load_uA;
	return REGULATOR_MODE_NORMAL;
}

static const regulator_ops hs_reg_ops={
	.enable=hs_reg_enable,
	.disable=hs_reg_disable,
	.set_mode=hs_reg_set_mode,
	.get_optimum_mode=hs_reg_optimum_mode,
};

static int hs_reset_op(reset_controller*controller,uint32_t id){
	hs_reset_state*state=controller?controller->private:NULL;
	(void)id;
	if(state)state->resets++;
	return 0;
}

static int hs_reset_assert(reset_controller*controller,uint32_t id){
	hs_reset_state*state=controller?controller->private:NULL;
	(void)id;
	if(state)state->asserts++;
	return 0;
}

static int hs_reset_deassert(reset_controller*controller,uint32_t id){
	hs_reset_state*state=controller?controller->private:NULL;
	(void)id;
	if(state)state->deasserts++;
	return 0;
}

static const reset_controller_ops hs_reset_ops={
	.reset=hs_reset_op,
	.assert_reset=hs_reset_assert,
	.deassert_reset=hs_reset_deassert,
};

static int hs_node_offsets(fdt tree,int*phy_node,int*provider_node){
	*phy_node=fdt_path_offset(tree,"/usb@1000/ulpi/phy");
	*provider_node=fdt_path_offset(tree,"/reset-controller");
	if(*phy_node<0||*provider_node<0)return EIO;
	return 0;
}

static int hs_tree(uint8_t*blob,size_t size,int*phy_node,int*provider_node){
	static const uint8_t sequence[]={
		0x00,0x44,0x01,0x6b,0x02,0x24,0x03,0x13,
	};
	static const char reset_names[]="phy\0por";
	uint32_t resets[]={cpu_to_fdt32(1),cpu_to_fdt32(0),
		cpu_to_fdt32(1),cpu_to_fdt32(1)};
	fdt tree=blob;
	int usb,ulpi,phy,provider;
	if(fdt_create_empty_tree(blob,size))return EIO;
	if((provider=fdt_add_subnode(tree,0,"reset-controller"))<0)return EIO;
	if(fdt_setprop_u32(tree,provider,"phandle",1)||
	   fdt_setprop_u32(tree,provider,"#reset-cells",1))return EIO;
	if((usb=fdt_add_subnode(tree,0,"usb@1000"))<0)return EIO;
	if((ulpi=fdt_add_subnode(tree,usb,"ulpi"))<0)return EIO;
	if((phy=fdt_add_subnode(tree,ulpi,"phy"))<0)return EIO;
	if(fdt_setprop_string(tree,phy,"compatible","qcom,usb-hs-phy-msm8916")||
	   fdt_setprop(tree,phy,"qcom,init-seq",sequence,sizeof(sequence))||
	   fdt_setprop(tree,phy,"resets",resets,sizeof(resets))||
	   fdt_setprop(tree,phy,"reset-names",reset_names,sizeof(reset_names))||
	   fdt_setprop_string(tree,phy,"status","okay"))return EIO;
	return hs_node_offsets(tree,phy_node,provider_node);
}

static void test_init_sequence(void){
	uint8_t blob[2048];
	fdt tree=blob;
	device dev={.status=DEVICE_STARTED};
	qcom_usb_hs_phy phy={0};
	int phy_node,provider_node,rr;
	if(hs_tree(blob,sizeof(blob),&phy_node,&provider_node))return;
	dev.of=(of_node){.fdt=&tree,.node=phy_node};
	check(qcom_usb_hs_parse_init_seq(&dev,&phy)==0&&
		phy.init_seq_count==4&&phy.init_seq[0].address==0&&
		phy.init_seq[0].value==0x44&&phy.init_seq[3].address==3&&
		phy.init_seq[3].value==0x13,
		"parse explicit init sequence entries including address zero");
	check(fdt_setprop(tree,phy_node,"qcom,init-seq",(uint8_t[]){0,1,2},3)==0&&
		qcom_usb_hs_parse_init_seq(&dev,&phy)==EINVAL&&
		phy.init_seq_count==4,"reject an odd init sequence length");
	rr=fdt_delprop(tree,phy_node,"qcom,init-seq");
	check(!rr&&!hs_node_offsets(tree,&phy_node,&provider_node),
		"remove the init sequence property");
	dev.of.node=phy_node;
	check(qcom_usb_hs_parse_init_seq(&dev,&phy)==0&&
		!phy.init_seq&&!phy.init_seq_count,
		"accept an absent or zero-length init sequence");
	free(phy.init_seq);
}

static void test_reset_names(void){
	uint8_t blob[2048];
	fdt tree=blob;
	device provider_dev={.status=DEVICE_STARTED};
	device consumer={.status=DEVICE_STARTED};
	hs_reset_state state={0};
	reset_controller controller={.private=&state,.ops=&hs_reset_ops,.count=2};
	qcom_usb_hs_phy phy={0};
	uint32_t one[]={cpu_to_fdt32(1),cpu_to_fdt32(0)};
	int phy_node,provider_node,rr;
	if(hs_tree(blob,sizeof(blob),&phy_node,&provider_node))return;
	consumer.of=(of_node){.fdt=&tree,.node=phy_node};
	controller.dev=&provider_dev;
	controller.of_fdt=tree;
	controller.of_node=provider_node;
	controller.of_node_valid=true;
	check(!reset_controller_register(&controller),"register a reset provider");
	rr=qcom_usb_hs_get_resets(&consumer,&phy);
	check(rr==0&&phy.por_reset,"resolve only the named POR reset");
	check(!reset_control_reset(phy.por_reset)&&state.resets==1,
		"use only the POR reset-provider ID");
	reset_control_put(phy.por_reset);
	phy.por_reset=NULL;
	check(!fdt_delprop(tree,phy_node,"reset-names")&&
		!hs_node_offsets(tree,&phy_node,&provider_node),
		"remove reset names");
	consumer.of.node=phy_node;
	controller.of_node=provider_node;
	check(qcom_usb_hs_get_resets(&consumer,&phy)==0&&
		!phy.por_reset,"do not substitute an unnamed GCC reset for POR");
	check(!fdt_setprop(tree,phy_node,"resets",one,sizeof(one))&&
		!hs_node_offsets(tree,&phy_node,&provider_node),
		"truncate the reset list");
	consumer.of.node=phy_node;
	controller.of_node=provider_node;
	check(qcom_usb_hs_get_resets(&consumer,&phy)==0&&
		!phy.por_reset,
		"keep an absent POR reset optional");
	check(!fdt_setprop_string(tree,phy_node,"reset-names","por")&&
		!hs_node_offsets(tree,&phy_node,&provider_node),
		"restore reset names for an unavailable POR provider");
	consumer.of.node=phy_node;
	controller.of_node=provider_node;
	check(!reset_controller_unregister(&controller),"withdraw the POR provider");
	check(qcom_usb_hs_get_resets(&consumer,&phy)==EPROBE_DEFER&&!phy.por_reset,
		"defer a named POR reset whose provider is unavailable");
}

static bool hs_regs_register(
	device*dev,const char*low_name,const char*high_name,
	hs_reg_state*low_state,hs_reg_state*high_state,
	regulator_dev**low_dev,regulator_dev**high_dev,
	regulator**low,regulator**high
){
	static regulator_desc desc[2];
	regulator_config config[2];
	desc[0]=(regulator_desc){.name=low_name,.ops=&hs_reg_ops,
		.n_voltages=1,.fixed_uV=1800000};
	desc[1]=(regulator_desc){.name=high_name,.ops=&hs_reg_ops,
		.n_voltages=1,.fixed_uV=3300000};
	config[0]=(regulator_config){.dev=dev,.driver_data=low_state};
	config[1]=(regulator_config){.dev=dev,.driver_data=high_state};
	*low_dev=regulator_register(&desc[0],&config[0]);
	*high_dev=regulator_register(&desc[1],&config[1]);
	if(!*low_dev||!*high_dev)return false;
	*low=regulator_get(NULL,low_name);
	*high=regulator_get(NULL,high_name);
	return *low&&*high;
}

static void hs_regs_release(
	regulator*low,regulator*high,
	regulator_dev*low_dev,regulator_dev*high_dev
){
	if(low)regulator_put(low);
	if(high)regulator_put(high);
	if(low_dev)regulator_unregister(low_dev);
	if(high_dev)regulator_unregister(high_dev);
}

static void hs_bind_transport(
	qcom_usb_hs_phy*phy,device*controller,hs_ulpi_mock*mock
){
	ulpi*interface=ulpi_register_interface(controller,&hs_ulpi_ops,mock);
	phy->ulpi=ulpi_get_by_controller(controller);
	phy->lane=(struct phy){.private=phy};
	(void)interface;
}

static void hs_unbind_transport(qcom_usb_hs_phy*phy,device*controller){
	ulpi*interface=ulpi_get_by_controller(controller);
	if(phy->ulpi)ulpi_put(phy->ulpi);
	phy->ulpi=NULL;
	if(interface){
		ulpi_put(interface);
		(void)ulpi_unregister_interface(interface);
	}
}

static void test_mode_and_power(void){
	device controller={.status=DEVICE_STARTED};
	device reg_dev={.status=DEVICE_STARTED};
	device reset_dev={.status=DEVICE_STARTED};
	device reset_consumer={.status=DEVICE_STARTED};
	hs_ulpi_mock mock={0};
	hs_clk_state ref_state={0},sleep_state={0};
	hs_reg_state low_state={0},high_state={0};
	hs_reset_state reset_state={0};
	clk_hw ref_hw={.name="usb-hs-test-ref",.ops=&hs_clk_ops,.private=&ref_state};
	clk_hw sleep_hw={.name="usb-hs-test-sleep",.ops=&hs_clk_ops,.private=&sleep_state};
	clk ref={.hw=&ref_hw},sleep={.hw=&sleep_hw};
	reset_controller reset_controller={.dev=&reset_dev,.ops=&hs_reset_ops,
		.count=2,.private=&reset_state};
	reset_control*reset=NULL;
	regulator_dev*low_dev=NULL,*high_dev=NULL;
	regulator*low=NULL,*high=NULL;
	qcom_usb_hs_phy phy={0};
	hs_bind_transport(&phy,&controller,&mock);
	phy.ref_clk=&ref;
	phy.sleep_clk=&sleep;
	phy.init_seq=zalloc(4*sizeof(*phy.init_seq));
	if(phy.init_seq)phy.init_seq_count=4;
	if(phy.init_seq){
		phy.init_seq[0]=(qcom_usb_hs_seq){.address=1,.value=0x6b};
		phy.init_seq[1]=(qcom_usb_hs_seq){.address=2,.value=0x24};
		phy.init_seq[2]=(qcom_usb_hs_seq){.address=0,.value=0x44};
		phy.init_seq[3]=(qcom_usb_hs_seq){.address=3,.value=0x13};
	}
	check(!reset_controller_register(&reset_controller),"register power reset provider");
	reset=reset_control_get_from_provider(&reset_consumer,&reset_dev,0);
	phy.por_reset=reset;
	check(hs_regs_register(&reg_dev,"usb-hs-test-v1p8","usb-hs-test-v3p3",
		&low_state,&high_state,&low_dev,&high_dev,&low,&high),
		"register both PHY supplies");
	phy.v1p8=low;
	phy.v3p3=high;
	phy.external_vbus=true;
	check(qcom_usb_hs_set_mode(&phy.lane,PHY_MODE_USB_DEVICE,0)==0&&
		(mock.registers[QCOM_USB_HS_ULPI_SET(QCOM_USB_HS_ULPI_PWR_CLK_MNG_REG)]&
			QCOM_USB_HS_ULPI_PWR_OTG_COMP_DISABLE)&&
		(mock.registers[QCOM_USB_HS_ULPI_SET(QCOM_USB_HS_ULPI_MISC_A)]&
			QCOM_USB_HS_ULPI_MISC_A_VBUSVLDEXTSEL),
		"program external device VBUS mode");
	check(!(mock.registers[QCOM_USB_HS_ULPI_SET(QCOM_USB_HS_ULPI_MISC_A)]&
			QCOM_USB_HS_ULPI_MISC_A_VBUSVLDEXT),
		"leave VBUS-valid low without an extcon provider");
	check(mock.registers[QCOM_USB_HS_ULPI_CLR(QCOM_USB_HS_ULPI_MISC_A)]&
			QCOM_USB_HS_ULPI_MISC_A_VBUSVLDEXT,
		"clear a firmware-forced VBUS-valid input before selecting external VBUS");
	check(qcom_usb_hs_set_mode(&phy.lane,PHY_MODE_USB_HOST,0)==0&&
		(mock.registers[QCOM_USB_HS_ULPI_CLR(QCOM_USB_HS_ULPI_MISC_A)]&
			QCOM_USB_HS_ULPI_MISC_A_VBUSVLDEXTSEL),
		"program external host VBUS mode without asserting VBUS");
	check(qcom_usb_hs_set_mode(&phy.lane,PHY_MODE_USB_DEVICE,0)==0&&
		qcom_usb_hs_power_on(&phy.lane)==0&&
		ref_state.enables==1&&sleep_state.enables==1&&low_state.enables==1&&
		high_state.enables==1&&reset_state.resets==1&&
		mock.registers[QCOM_USB_HS_ULPI_EXT_VENDOR_SPECIFIC+1]==0x6b&&
		mock.registers[QCOM_USB_HS_ULPI_EXT_VENDOR_SPECIFIC+2]==0x24,
		"power on clocks, rails, init sequence and POR reset");
	check(!mock.registers[QCOM_USB_HS_ULPI_EXT_VENDOR_SPECIFIC]&&
		!mock.registers[QCOM_USB_HS_ULPI_EXT_VENDOR_SPECIFIC+3]&&
		!(mock.registers[0x04]&0x18),
		"stop vendor writes at the zero address and preserve normal OpMode");
	qcom_usb_hs_power_off(&phy.lane);
	check(ref_state.disables==1&&sleep_state.disables==1&&
		low_state.disables==1&&high_state.disables==1&&
		!phy.ref_enabled&&!phy.sleep_enabled&&!phy.v1p8_enabled&&!phy.v3p3_enabled,
		"power off supplies and clocks in reverse ownership");
	hs_regs_release(low,high,low_dev,high_dev);
	phy.v1p8=phy.v3p3=NULL;
	if(reset)reset_control_put(reset);
	phy.por_reset=NULL;
	(void)reset_controller_unregister(&reset_controller);
	free(phy.init_seq);
	hs_unbind_transport(&phy,&controller);
}

static void test_power_failure(void){
	device controller={.status=DEVICE_STARTED};
	device reg_dev={.status=DEVICE_STARTED};
	hs_ulpi_mock mock={0};
	hs_clk_state ref_state={0},sleep_state={0};
	hs_reg_state low_state={0},high_state={.fail=EIO};
	clk_hw ref_hw={.name="usb-hs-test-fail-ref",.ops=&hs_clk_ops,.private=&ref_state};
	clk_hw sleep_hw={.name="usb-hs-test-fail-sleep",.ops=&hs_clk_ops,.private=&sleep_state};
	clk ref={.hw=&ref_hw},sleep={.hw=&sleep_hw};
	regulator_dev*low_dev=NULL,*high_dev=NULL;
	regulator*low=NULL,*high=NULL;
	qcom_usb_hs_phy phy={0};
	hs_bind_transport(&phy,&controller,&mock);
	phy.ref_clk=&ref;
	phy.sleep_clk=&sleep;
	check(hs_regs_register(&reg_dev,"usb-hs-test-fail-v1p8","usb-hs-test-fail-v3p3",
		&low_state,&high_state,&low_dev,&high_dev,&low,&high),
		"register a failing PHY rail");
	phy.v1p8=low;
	phy.v3p3=high;
	check(qcom_usb_hs_power_on(&phy.lane)==EIO&&
		low_state.enables==1&&low_state.disables==1&&
		ref_state.disables==1&&sleep_state.disables==1&&
		!phy.ref_enabled&&!phy.sleep_enabled&&!phy.v1p8_enabled&&!phy.v3p3_enabled,
		"unwind earlier clocks and rail after a later rail failure");
	hs_regs_release(low,high,low_dev,high_dev);
	phy.v1p8=phy.v3p3=NULL;
	hs_unbind_transport(&phy,&controller);
}

static void test_interrupt_mode(void){
	device controller={.status=DEVICE_STARTED};
	hs_ulpi_mock mock={0};
	qcom_usb_hs_phy phy={0};
	hs_bind_transport(&phy,&controller,&mock);
	check(qcom_usb_hs_set_mode(&phy.lane,PHY_MODE_USB_DEVICE_HS,0)==0&&
		mock.registers[QCOM_USB_HS_ULPI_USB_INT_EN_RISE]==
			QCOM_USB_HS_ULPI_INT_SESS_VALID&&
		mock.registers[QCOM_USB_HS_ULPI_USB_INT_EN_FALL]==
			QCOM_USB_HS_ULPI_INT_SESS_VALID,
		"enable device session-valid interrupts");
	check(qcom_usb_hs_set_mode(&phy.lane,PHY_MODE_USB_HOST_HS,0)==0&&
		mock.registers[QCOM_USB_HS_ULPI_USB_INT_EN_RISE]==
			QCOM_USB_HS_ULPI_INT_IDGRD&&
		mock.registers[QCOM_USB_HS_ULPI_USB_INT_EN_FALL]==
			QCOM_USB_HS_ULPI_INT_IDGRD,
		"enable host ID-ground interrupts");
	check(qcom_usb_hs_set_mode(&phy.lane,PHY_MODE_USB_OTG,0)==0&&
		mock.registers[QCOM_USB_HS_ULPI_USB_INT_EN_RISE]==
			(QCOM_USB_HS_ULPI_INT_IDGRD|QCOM_USB_HS_ULPI_INT_SESS_VALID),
		"enable both interrupts for OTG");
	check(qcom_usb_hs_set_mode(&phy.lane,PHY_MODE_PCIE,0)==EINVAL,
		"reject a non-USB PHY mode");
	hs_unbind_transport(&phy,&controller);
}

static int qcom_usb_hs_selftest(void){
	passed=failed=0;
	test_init_sequence();
	test_reset_names();
	test_mode_and_power();
	test_power_failure();
	test_interrupt_mode();
	log_info("Qualcomm USB HS PHY self test done: %u passed, %u failed",passed,failed);
	errno=0;
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_usb_hs,"qcom-usb-hs",
	"Qualcomm USB HS ULPI PHY",qcom_usb_hs_selftest,SELFTEST_DEFAULT);
