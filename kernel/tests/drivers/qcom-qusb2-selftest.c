// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "qcom-qusb2-test"
#include"../../drivers/soc/phy/qcom/qcom-qusb2.h"
#include<errno.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/storage/eeprom.h>
#include<kernel/tests/selftest.h>
#include<kernel/mm/mmio.h>

#define TEST_BASE 0x88e2000U
#define TEST_SIZE 0x300U
#define TEST_TRIM_PHANDLE 0x71000001U

typedef struct qusb2_test{
	fdt tree;
	uint8_t blob[4096];
	uint32_t storage[TEST_SIZE/sizeof(uint32_t)];
	device dev;
	device_mem mem;
	eeprom_device eeprom;
	uint8_t trim[16];
	unsigned passed,failed;
}qusb2_test;

typedef struct qusb2_order{
	uint8_t events[32];
	unsigned count;
}qusb2_order;

enum qusb2_order_event{
	ORDER_REG0=1,ORDER_REG1,ORDER_REG2,ORDER_REF_SRC,ORDER_IFACE,
	ORDER_AHB,ORDER_ASSERT,ORDER_DEASSERT,ORDER_REF,
	ORDER_REG2_OFF=22,ORDER_REG1_OFF,ORDER_REG0_OFF,
	ORDER_REFSRC_OFF,ORDER_IFACE_OFF,ORDER_AHB_OFF,ORDER_ASSERT_OFF,
	ORDER_REF_OFF,
};

typedef struct qusb2_clk_state{
	unsigned enables,disables;
	int fail;
	qusb2_order*order;
	uint8_t enable_event,disable_event;
}qusb2_clk_state;

typedef struct qusb2_reg_state{
	unsigned enables,disables;
	int fail;
	qusb2_order*order;
	uint8_t enable_event,disable_event;
}qusb2_reg_state;

typedef struct qusb2_reset_state{
	unsigned asserts,deasserts;
	int fail_assert,fail_deassert;
	qusb2_order*order;
}qusb2_reset_state;

static void order_add(qusb2_order*order,uint8_t event){
	if(order&&order->count<ARRAYLEN(order->events))
		order->events[order->count++]=event;
}

static int qusb2_test_clk_enable(clk_hw*hw){
	qusb2_clk_state*state=hw?hw->private:NULL;
	if(!state)return EINVAL;
	if(state->fail)return state->fail;
	state->enables++;
	order_add(state->order,state->enable_event);
	return 0;
}

static void qusb2_test_clk_disable(clk_hw*hw){
	qusb2_clk_state*state=hw?hw->private:NULL;
	if(state){
		state->disables++;
		order_add(state->order,state->disable_event);
	}
}

static const clk_ops qusb2_test_clk_ops={
	.enable=qusb2_test_clk_enable,
	.disable=qusb2_test_clk_disable,
};

static int qusb2_test_reg_enable(regulator_dev*rdev){
	qusb2_reg_state*state=regulator_get_drvdata(rdev);
	if(!state)return EINVAL;
	if(state->fail)return state->fail;
	state->enables++;
	order_add(state->order,state->enable_event);
	return 0;
}

static int qusb2_test_reg_disable(regulator_dev*rdev){
	qusb2_reg_state*state=regulator_get_drvdata(rdev);
	if(!state)return EINVAL;
	state->disables++;
	order_add(state->order,state->disable_event);
	return 0;
}

static const regulator_ops qusb2_test_reg_ops={
	.enable=qusb2_test_reg_enable,
	.disable=qusb2_test_reg_disable,
};

static int qusb2_test_reset_assert(reset_controller*controller,uint32_t id){
	qusb2_reset_state*state=controller?controller->private:NULL;
	(void)id;
	if(!state)return EINVAL;
	if(state->fail_assert)return state->fail_assert;
	state->asserts++;
	order_add(state->order,state->asserts==1?ORDER_ASSERT:ORDER_ASSERT_OFF);
	return 0;
}

static int qusb2_test_reset_deassert(reset_controller*controller,uint32_t id){
	qusb2_reset_state*state=controller?controller->private:NULL;
	(void)id;
	if(!state)return EINVAL;
	if(state->fail_deassert)return state->fail_deassert;
	state->deasserts++;
	order_add(state->order,ORDER_DEASSERT);
	return 0;
}

static const reset_controller_ops qusb2_test_reset_ops={
	.assert_reset=qusb2_test_reset_assert,
	.deassert_reset=qusb2_test_reset_deassert,
};

static void check(qusb2_test*test,bool ok,const char*message){
	if(ok)test->passed++;
	else{
		test->failed++;
		log_error("FAIL: %s",message);
	}
}

static int trim_read(eeprom_device*eeprom,uint32_t offset,void*buffer,size_t length){
	qusb2_test*test=eeprom->priv;
	if(offset>sizeof(test->trim)||length>sizeof(test->trim)-offset)return ERANGE;
	memcpy(buffer,test->trim+offset,length);
	return 0;
}

static const eeprom_ops trim_ops={
	.read=trim_read,
};

static int add_prop_u32(fdt tree,int node,const char*name,uint32_t value){
	return fdt_setprop_u32(tree,node,name,value);
}

static int add_vendor_fixture(qusb2_test*test){
	const uint32_t init_seq[]={
		cpu_to_fdt32(0xc8),cpu_to_fdt32(0x80),cpu_to_fdt32(0xb3),
		cpu_to_fdt32(0x84),cpu_to_fdt32(0x83),cpu_to_fdt32(0x88),
		cpu_to_fdt32(0xc0),cpu_to_fdt32(0x8c),cpu_to_fdt32(0x30),
		cpu_to_fdt32(0x08),cpu_to_fdt32(0x79),cpu_to_fdt32(0x0c),
		cpu_to_fdt32(0x21),cpu_to_fdt32(0x10),cpu_to_fdt32(0x14),
		cpu_to_fdt32(0x9c),cpu_to_fdt32(0x9f),cpu_to_fdt32(0x1c),
		cpu_to_fdt32(0x00),cpu_to_fdt32(0x18),
	};
	static const char clock_names[]=
		"ref_clk_src\0ref_clk\0cfg_ahb_clk\0iface_clk";
	static const char reg_names[]=
		"qusb_phy_base\0tune2_efuse_addr\0tcsr_conn_box_spare_0";
	const uint32_t reg[]={
		cpu_to_fdt32(TEST_BASE),cpu_to_fdt32(0x180),
		cpu_to_fdt32(0x7801f8),cpu_to_fdt32(4),
		cpu_to_fdt32(0x1fcb3e4),cpu_to_fdt32(4),
	};
	const fdt32_t trim_reference=cpu_to_fdt32(TEST_TRIM_PHANDLE);
	uint32_t cell_reg[]={cpu_to_fdt32(0),cpu_to_fdt32(1)};
	uint32_t clocks[4]={cpu_to_fdt32(0x71000010),cpu_to_fdt32(0x71000020),
		cpu_to_fdt32(0x71000030),cpu_to_fdt32(0x71000040)};
	uint32_t reset=cpu_to_fdt32(0x71000050);
	uint32_t supplies[3]={cpu_to_fdt32(0x71000060),cpu_to_fdt32(0x71000070),
		cpu_to_fdt32(0x71000080)};
	int provider,layout,cell,node,vendor;
	test->tree=test->blob;
	if(fdt_create_empty_tree(test->blob,sizeof(test->blob)))return EIO;
	if(add_prop_u32(test->tree,0,"#address-cells",1)||
	   add_prop_u32(test->tree,0,"#size-cells",1))return EIO;
	if((provider=fdt_add_subnode(test->tree,0,"eeprom"))<0||
	   fdt_setprop_string(test->tree,provider,"compatible","qcom,qusb2-test-nvmem")||
	   add_prop_u32(test->tree,provider,"#address-cells",1)||
	   add_prop_u32(test->tree,provider,"#size-cells",1))return EIO;
	if((layout=fdt_add_subnode(test->tree,provider,"nvmem-layout"))<0||
	   fdt_setprop_string(test->tree,layout,"compatible","fixed-layout")||
	   add_prop_u32(test->tree,layout,"#address-cells",1)||
	   add_prop_u32(test->tree,layout,"#size-cells",1))return EIO;
	if((cell=fdt_add_subnode(test->tree,layout,"hstx-trim@0"))<0||
	   fdt_setprop(test->tree,cell,"reg",cell_reg,sizeof(cell_reg))||
	   fdt_setprop(test->tree,cell,"phandle",&trim_reference,
		sizeof(trim_reference)))return EIO;
	if((vendor=fdt_add_subnode(test->tree,0,"usb@88e2000"))<0||
	   fdt_setprop_string(test->tree,vendor,"compatible","qcom,qusb2phy")||
	   fdt_setprop(test->tree,vendor,"reg",reg,sizeof(reg))||
	   fdt_setprop(test->tree,vendor,"reg-names",reg_names,
		sizeof(reg_names))||
	   fdt_setprop(test->tree,vendor,"qcom,qusb-phy-init-seq",
		init_seq,sizeof(init_seq))||
	   add_prop_u32(test->tree,vendor,"qcom,imp-res-offset-value",0x12)||
	   add_prop_u32(test->tree,vendor,"qcom,bias-ctrl-value",0x21)||
	   add_prop_u32(test->tree,vendor,"qcom,charge-ctrl-value",0x34)||
	   add_prop_u32(test->tree,vendor,"qcom,hstx-trim-value",0x45)||
	   add_prop_u32(test->tree,vendor,"qcom,preemphasis-level",0x56)||
	   add_prop_u32(test->tree,vendor,"qcom,preemphasis-width",0x67)||
	   add_prop_u32(test->tree,vendor,"qcom,hsdisc-trim-value",0x78)||
	   fdt_setprop(test->tree,vendor,"nvmem-cells",&trim_reference,
		sizeof(trim_reference))||
	   fdt_setprop(test->tree,vendor,"vdd-supply",&supplies[0],sizeof(supplies[0]))||
	   fdt_setprop(test->tree,vendor,"vdda18-supply",&supplies[1],sizeof(supplies[1]))||
	   fdt_setprop(test->tree,vendor,"vdda33-supply",&supplies[2],sizeof(supplies[2]))||
	   fdt_setprop(test->tree,vendor,"clocks",clocks,sizeof(clocks))||
	   fdt_setprop(test->tree,vendor,"clock-names",clock_names,
		sizeof(clock_names))||
	   fdt_setprop(test->tree,vendor,"resets",&reset,sizeof(reset))||
	   fdt_setprop_string(test->tree,vendor,"reset-names","phy_reset")||
	   fdt_setprop_string(test->tree,vendor,"phy_type","utmi")||
	   fdt_setprop_string(test->tree,vendor,"status","okay"))return EIO;
	if((node=fdt_add_subnode(test->tree,0,"usb@88e2400"))<0||
	   fdt_setprop_string(test->tree,node,"compatible","qcom,qusb2phy")||
	   fdt_setprop(test->tree,node,"reg",reg,sizeof(reg))||
	   fdt_setprop_string(test->tree,node,"status","okay"))return EIO;
	test->eeprom=(eeprom_device){
		.name="qcom-qusb2-trim",.ops=&trim_ops,.priv=test,
		.size=sizeof(test->trim),.read_only=true,
		.of_fdt=test->tree,.of_node_valid=true,
	};
	test->eeprom.of_node=of_path_offset(test->tree,"/eeprom");
	test->dev=(device){0};
	test->dev.of.fdt=&test->tree;
	test->dev.of.node=of_path_offset(test->tree,"/usb@88e2000");
	test->mem=(device_mem){
		.base=(uintptr_t)test->storage,.real=TEST_BASE,.length=TEST_SIZE,
	};
	test->dev.res=&test->mem;
	return 0;
}

static void bind_phy(qcom_qusb2_phy*qphy,qusb2_test*test,
	const struct qusb2_phy_cfg*cfg){
	*qphy=(qcom_qusb2_phy){
		.dev=&test->dev,
		.base=(uint8_t*)test->storage,
		.length=sizeof(test->storage),
		.cfg=cfg,
	};
	memcpy(qphy->regs,cfg->regs,sizeof(qphy->regs));
}

static void test_matches(qusb2_test*test){
	const driver*driver;
	of_match*msm=NULL,*sdm=NULL,*v2=NULL,*sdm845=NULL,*vendor_v2=NULL;
	of_match*vendor=NULL;
	driver=driver_find_by_compatible("qcom,msm8998-qusb2-phy",
		sizeof("qcom,msm8998-qusb2-phy")-1,&msm);
	check(test,driver&&driver_find_by_compatible("qcom,sdm660-qusb2-phy",
		sizeof("qcom,sdm660-qusb2-phy")-1,&sdm)==driver&&
		driver_find_by_compatible("qcom,qusb2-v2-phy",
		sizeof("qcom,qusb2-v2-phy")-1,&v2)==driver&&
		driver_find_by_compatible("qcom,sdm845-qusb2-phy",
		sizeof("qcom,sdm845-qusb2-phy")-1,&sdm845)==driver&&
		driver_find_by_compatible("qcom,qusb2phy-v2",
		sizeof("qcom,qusb2phy-v2")-1,&vendor_v2)==driver&&
		driver_find_by_compatible("qcom,qusb2phy",
		sizeof("qcom,qusb2phy")-1,&vendor)==driver,
		"bind MSM8998, SDM660, SDM845/v2 and generic vendor QUSB2 nodes");
	check(test,msm&&sdm&&v2&&sdm845&&vendor_v2&&vendor&&
		((const struct qusb2_phy_cfg*)msm->data)->update_tune1_with_efuse&&
		!((const struct qusb2_phy_cfg*)sdm->data)->update_tune1_with_efuse&&
		v2->data==sdm845->data&&v2->data==vendor_v2->data&&
		((const struct qusb2_phy_cfg*)v2->data)->update_tune1_with_efuse&&
		vendor->data!=v2->data&&
		((const struct qusb2_phy_cfg*)vendor->data)->vendor_binding,
		"select the documented TUNE bank and vendor binding variant");
}

static void test_vendor_fixture(qusb2_test*test){
	qcom_qusb2_phy qphy={0};
	qusb2_overrides*o;
	int node=of_path_offset(test->tree,"/usb@88e2000");
	int r;
	bind_phy(&qphy,test,&qusb2_vendor_phy_cfg);
	r=qusb2_read_downstream_sequence(&qphy);
	check(test,node>=0&&!r&&
		qphy.downstream_tbl_num==10&&qphy.downstream&&
		qphy.downstream_tbl[0].val==0xc8&&
		qphy.downstream_tbl[0].offset==0x80&&
		qphy.downstream_tbl[1].val==0xb3&&
		qphy.downstream_tbl[1].offset==0x84&&
		qphy.downstream_tbl[9].val==0x00&&
		qphy.downstream_tbl[9].offset==0x18,
		"parse every value/offset pair from the vendor init sequence");
	check(test,!qusb2_validate_layout(&qphy),
		"validate the vendor sequence against the mapped register window");
	qusb2_read_overrides(&qphy);
	o=&qphy.overrides;
	check(test,o->imp_res_offset.present&&o->imp_res_offset.value==0x12&&
		o->bias_ctrl.present&&o->bias_ctrl.value==0x21&&
		o->charge_ctrl.present&&o->charge_ctrl.value==0x34&&
		o->hstx_trim.present&&o->hstx_trim.value==0x45&&
		o->preemphasis.present&&o->preemphasis.value==0x56&&
		o->preemphasis_width.present&&o->preemphasis_width.value==0x67&&
		o->hsdisc_trim.present&&o->hsdisc_trim.value==0x78,
		"consume every vendor tuning property without aliasing them");
	check(test,fdt_stringlist_search(test->tree,node,"clock-names",
		"ref_clk_src")==0&&
		fdt_stringlist_search(test->tree,node,"clock-names",
		"ref_clk")==1&&
		fdt_stringlist_search(test->tree,node,"clock-names",
		"cfg_ahb_clk")==2&&
		fdt_stringlist_search(test->tree,node,"clock-names",
		"iface_clk")==3&&
		of_count_u32(&test->dev.of,"clocks")==4,
		"describe all vendor reference, configuration and interface clocks");
	check(test,fdt_stringlist_search(test->tree,node,"reset-names",
		"phy_reset")==0&&of_count_u32(&test->dev.of,"resets")==1&&
		fdt_getprop(test->tree,node,"vdd-supply",NULL)&&
		fdt_getprop(test->tree,node,"vdda18-supply",NULL)&&
		fdt_getprop(test->tree,node,"vdda33-supply",NULL),
		"describe the vendor reset and all three PHY supplies");
	check(test,of_count_u32(&test->dev.of,"nvmem-cells")==1,
		"describe the fused trim cell in the vendor fixture");
	free(qphy.downstream_tbl);
}

static void test_vendor_requires_sequence(qusb2_test*test){
	const driver*driver;
	of_match*match=NULL;
	qcom_qusb2_phy qphy={0};
	device dev=test->dev;
	int node=of_path_offset(test->tree,"/usb@88e2400");
	driver=driver_find_by_compatible("qcom,qusb2phy",
		sizeof("qcom,qusb2phy")-1,&match);
	dev.of.node=node;
	dev.of.match=match;
	dev.data=&qphy;
	check(test,driver&&match&&node>=0&&driver->probe,
		"find the generic vendor QUSB2 driver probe");
	check(test,driver&&driver->probe(&dev)==EINVAL&&
		!qphy.downstream_tbl,
		"reject a vendor node without an explicit offset/value sequence");
}

static void test_trim(qusb2_test*test){
	qcom_qusb2_phy qphy={0};
	uint32_t cell_reg[]={cpu_to_fdt32(0),cpu_to_fdt32(1)};
	uint32_t reg[]={cpu_to_fdt32(0),cpu_to_fdt32(2)};
	int cell=of_path_offset(test->tree,"/eeprom/nvmem-layout/hstx-trim@0");
	int r,trim_result;
	bind_phy(&qphy,test,&qusb2_vendor_phy_cfg);
	test->trim[0]=0x0b;
	r=eeprom_register_device(&test->eeprom);
	trim_result=qusb2_get_trim_cell(&qphy);
	check(test,r==0&&!trim_result&&qphy.trim_cell,
		"acquire the single-byte fused trim cell");
	mmio_write32(qphy.base+qphy.regs[QUSB2PHY_PORT_TUNE1],0x4c);
	mmio_write32(qphy.base+qphy.regs[QUSB2PHY_PORT_TUNE2],0xa5);
	check(test,!qusb2_apply_trim(&qphy)&&
		mmio_read32(qphy.base+qphy.regs[QUSB2PHY_PORT_TUNE1])==0x4c&&
		mmio_read32(qphy.base+qphy.regs[QUSB2PHY_PORT_TUNE2])==0xb5,
		"apply a known trim to the vendor TUNE2 high nibble only");
	qphy.cfg=&msm8998_phy_cfg;
	mmio_write32(qphy.base+qphy.regs[QUSB2PHY_PORT_TUNE1],0x4c);
	mmio_write32(qphy.base+qphy.regs[QUSB2PHY_PORT_TUNE2],0xa5);
	check(test,!qusb2_apply_trim(&qphy)&&
		mmio_read32(qphy.base+qphy.regs[QUSB2PHY_PORT_TUNE1])==0xbc&&
		mmio_read32(qphy.base+qphy.regs[QUSB2PHY_PORT_TUNE2])==0xa5,
		"select the documented TUNE1 bank and preserve the low nibble");
	qphy.cfg=&qusb2_vendor_phy_cfg;
	test->trim[0]=0;
	mmio_write32(qphy.base+qphy.regs[QUSB2PHY_PORT_TUNE1],0x4c);
	mmio_write32(qphy.base+qphy.regs[QUSB2PHY_PORT_TUNE2],0xa5);
	check(test,!qusb2_apply_trim(&qphy)&&
		mmio_read32(qphy.base+qphy.regs[QUSB2PHY_PORT_TUNE1])==0x4c&&
		mmio_read32(qphy.base+qphy.regs[QUSB2PHY_PORT_TUNE2])==0xa5,
		"retain the default tuning for an unfused zero trim");
	check(test,cell>=0&&!fdt_setprop(test->tree,cell,"reg",reg,sizeof(reg))&&
		qusb2_get_trim_cell(&qphy)==EINVAL&&!qphy.trim_cell,
		"reject a trim cell wider than one byte");
	check(test,!fdt_setprop(test->tree,cell,"reg",cell_reg,sizeof(cell_reg))&&
		!qusb2_get_trim_cell(&qphy)&&qphy.trim_cell,
		"restore the single-byte trim cell after validation");
	nvmem_cell_put(qphy.trim_cell);
	qphy.trim_cell=NULL;
	r=eeprom_unregister_device(&test->eeprom);
	trim_result=qusb2_get_trim_cell(&qphy);
	check(test,!r&&trim_result==EPROBE_DEFER&&!qphy.trim_cell,
		"defer when a declared trim cell has no registered provider");
	check(test,!fdt_delprop(test->tree,test->dev.of.node,"nvmem-cells")&&
		!qusb2_get_trim_cell(&qphy)&&!qphy.trim_cell&&
		!qusb2_apply_trim(&qphy),
		"treat an absent optional trim cell as unfused and retain defaults");
}

static void reset_order(qusb2_order*order){
	memzero(order,sizeof(*order));
}

static void reset_lifecycle_counters(
	qusb2_clk_state*clocks,qusb2_reg_state*regs,qusb2_reset_state*reset,
	qusb2_order*order
){
	for(unsigned i=0;i<4;i++){
		clocks[i].enables=0;
		clocks[i].disables=0;
	}
	for(unsigned i=0;i<3;i++){
		regs[i].enables=0;
		regs[i].disables=0;
	}
	reset->asserts=0;
	reset->deasserts=0;
	reset_order(order);
}

static void test_lifecycle(qusb2_test*test){
	static const char*const names[]={
		"qcom-qusb2-test-vdd","qcom-qusb2-test-vdda-pll",
		"qcom-qusb2-test-vdda-phy-dpdm",
	};
	static const uint8_t init_order[]={
		ORDER_REG0,ORDER_REG1,ORDER_REG2,ORDER_REF_SRC,ORDER_IFACE,
		ORDER_AHB,ORDER_ASSERT,ORDER_DEASSERT,ORDER_REF,
	};
	static const uint8_t exit_order[]={
		ORDER_REF_OFF,ORDER_ASSERT_OFF,ORDER_AHB_OFF,ORDER_IFACE_OFF,
		ORDER_REFSRC_OFF,ORDER_REG2_OFF,ORDER_REG1_OFF,ORDER_REG0_OFF,
	};
	static const uint8_t reg_enable_order[]={
		ORDER_REG0,ORDER_REG1,ORDER_REG2,
	};
	static const uint8_t reg_disable_order[]={
		ORDER_REG0_OFF,ORDER_REG1_OFF,ORDER_REG2_OFF,
	};
	static const uint8_t clk_enable_order[]={
		ORDER_REF_SRC,ORDER_IFACE,ORDER_AHB,ORDER_REF,
	};
	static const uint8_t clk_disable_order[]={
		ORDER_REFSRC_OFF,ORDER_IFACE_OFF,ORDER_AHB_OFF,ORDER_REF_OFF,
	};
	regulator_desc desc[3]={0};
	regulator_config config[3]={0};
	regulator_dev*rdev[3]={0};
	regulator*rails[3]={0};
	device reg_dev={.status=DEVICE_STARTED};
	qusb2_reg_state reg_state[3]={0};
	qusb2_clk_state clk_state[4]={0};
	clk_hw hw[4]={0};
	clk clocks[4]={0};
	qusb2_order order={0};
	qusb2_reset_state reset_state={.order=&order};
	device reset_dev={.status=DEVICE_STARTED};
	reset_controller controller={
		.dev=&reset_dev,.ops=&qusb2_test_reset_ops,.count=1,
		.private=&reset_state,
	};
	reset_control*control=NULL;
	qcom_qusb2_phy qphy;
	uint8_t*status;
	int init_result;
	bool reset_registered;
	for(unsigned i=0;i<3;i++){
		reg_state[i].order=&order;
		reg_state[i].enable_event=reg_enable_order[i];
		reg_state[i].disable_event=reg_disable_order[i];
		desc[i]=(regulator_desc){.name=names[i],.ops=&qusb2_test_reg_ops};
		config[i]=(regulator_config){
			.dev=&reg_dev,.driver_data=&reg_state[i],
		};
		rdev[i]=regulator_register(&desc[i],&config[i]);
		rails[i]=rdev[i]?regulator_get(NULL,names[i]):NULL;
	}
	for(unsigned i=0;i<4;i++){
		clk_state[i].order=&order;
		clk_state[i].enable_event=clk_enable_order[i];
		clk_state[i].disable_event=clk_disable_order[i];
		hw[i]=(clk_hw){
			.name=names[0],.ops=&qusb2_test_clk_ops,
			.private=&clk_state[i],
		};
		clocks[i].hw=&hw[i];
	}
	reset_registered=!reset_controller_register(&controller);
	if(reset_registered)
		control=reset_control_get_from_provider(&test->dev,&reset_dev,0);
	check(test,rdev[0]&&rdev[1]&&rdev[2]&&rails[0]&&rails[1]&&rails[2]&&
		reset_registered&&control,
		"register all three QUSB2 supplies and the PHY reset for testing");
	bind_phy(&qphy,test,&qusb2_vendor_phy_cfg);
	qphy.ref_clk_src=&clocks[0];
	qphy.iface_clk=&clocks[1];
	qphy.cfg_ahb_clk=&clocks[2];
	qphy.ref_clk=&clocks[3];
	qphy.reset=control;
	memcpy(qphy.vregs,rails,sizeof(rails));
	qphy.downstream=true;
	qphy.lane=(phy){.dev=&test->dev,.private=&qphy};
	status=qphy.base+qphy.regs[QUSB2PHY_PLL_STATUS];
	memzero(qphy.base,qphy.length);
	*status=PLL_LOCKED;
	init_result=qcom_qusb2_init(&qphy.lane);
	check(test,!init_result&&qphy.initialized&&
		order.count==ARRAYLEN(init_order)&&
		!memcmp(order.events,init_order,sizeof(init_order)),
		"initialize and enable resources in the documented order");
	check(test,reg_state[0].enables==1&&reg_state[1].enables==1&&
		reg_state[2].enables==1&&clk_state[0].enables==1&&
		clk_state[1].enables==1&&clk_state[2].enables==1&&
		clk_state[3].enables==1&&reset_state.asserts==1&&
		reset_state.deasserts==1,
		"enable each rail, clock and reset exactly once during init");
	qcom_qusb2_exit(&qphy.lane);
	check(test,!qphy.initialized&&order.count==
		ARRAYLEN(init_order)+ARRAYLEN(exit_order)&&
		!memcmp(order.events+ARRAYLEN(init_order),exit_order,
		sizeof(exit_order)),
		"exit and unwind resources in reverse order");
	check(test,reg_state[0].disables==1&&reg_state[1].disables==1&&
		reg_state[2].disables==1&&clk_state[0].disables==1&&
		clk_state[1].disables==1&&clk_state[2].disables==1&&
		clk_state[3].disables==1&&reset_state.asserts==2&&
		mmio_read32(qphy.base+
		qphy.regs[QUSB2PHY_PORT_POWERDOWN])&POWER_DOWN,
		"disable each resource and power down the PHY on exit");
	reset_lifecycle_counters(clk_state,reg_state,&reset_state,&order);
	memzero(qphy.base,qphy.length);
	check(test,qcom_qusb2_init(&qphy.lane)==EBUSY&&!qphy.initialized&&
		reg_state[0].disables==1&&reg_state[1].disables==1&&
		reg_state[2].disables==1&&clk_state[0].disables==1&&
		clk_state[1].disables==1&&clk_state[2].disables==1&&
		clk_state[3].disables==1&&reset_state.asserts==2&&
		reset_state.deasserts==1,
		"unwind every resource when the PLL never reports ready");
	reset_lifecycle_counters(clk_state,reg_state,&reset_state,&order);
	memzero(qphy.base,qphy.length);
	*status=PLL_LOCKED;
	clk_state[2].fail=EIO;
	check(test,qcom_qusb2_init(&qphy.lane)==EIO&&!qphy.initialized&&
		reg_state[0].disables==1&&reg_state[1].disables==1&&
		reg_state[2].disables==1&&clk_state[0].enables==1&&
		clk_state[0].disables==1&&clk_state[1].enables==1&&
		clk_state[1].disables==1&&!clk_state[2].disables&&
		!reset_state.asserts&&!clk_state[3].enables,
		"unwind clocks and rails when the configuration clock fails");
	clk_state[2].fail=0;
	reset_lifecycle_counters(clk_state,reg_state,&reset_state,&order);
	memzero(qphy.base,qphy.length);
	*status=PLL_LOCKED;
	clk_state[3].fail=EIO;
	check(test,qcom_qusb2_init(&qphy.lane)==EIO&&!qphy.initialized&&
		reg_state[0].disables==1&&reg_state[1].disables==1&&
		reg_state[2].disables==1&&clk_state[0].disables==1&&
		clk_state[1].disables==1&&clk_state[2].disables==1&&
		!clk_state[3].disables&&reset_state.asserts==2&&
		reset_state.deasserts==1,
		"reassert reset and unwind all earlier resources on ref clock failure");
	for(unsigned i=0;i<3;i++){
		if(rails[i])regulator_put(rails[i]);
		rails[i]=NULL;
	}
	for(unsigned i=0;i<3;i++)
		if(rdev[i])(void)regulator_unregister(rdev[i]);
	if(control)reset_control_put(control);
	if(reset_registered)(void)reset_controller_unregister(&controller);
}

static int qcom_qusb2_selftest(void){
	static bool ran;
	static int result;
	qusb2_test*test;
	if(ran)return result;
	ran=true;
	if(!(test=zalloc(sizeof(*test)))){
		result=ENOMEM;
		return result;
	}
	if((result=add_vendor_fixture(test))!=0)goto out;
	test_matches(test);
	test_vendor_fixture(test);
	test_vendor_requires_sequence(test);
	test_trim(test);
	test_lifecycle(test);
	log_info("=== Qualcomm QUSB2 PHY self test: %u passed, %u failed ===",
		test->passed,test->failed);
	result=test->failed?EIO:0;
out:
	free(test);
	return result;
}

REGISTER_DRIVER_SELFTEST(qcom_qusb2,"qcom-qusb2",
	"Qualcomm QUSB2 PHY calibration and resource self test",
	qcom_qusb2_selftest,SELFTEST_DEFAULT);
