// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "qcom-qmp-usbc-test"
#include"../../drivers/soc/phy/qcom/qcom-qmp-usbc/qcom-qmp-usbc.h"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>

#define TEST_BASE 0xc010000U
#define TEST_SIZE 0x1000U

typedef struct qcom_qmp_usbc_test{
	fdt tree;
	uint8_t blob[4096];
	device_mem mem;
	device dev;
	uint8_t regs[TEST_SIZE];
	unsigned passed,failed;
}qcom_qmp_usbc_test;

static void check(qcom_qmp_usbc_test*test,bool ok,const char*message){
	if(ok)test->passed++;
	else{
		test->failed++;
		log_error("FAIL: %s",message);
	}
}

static int set_prop_u32(fdt tree,int node,const char*name,uint32_t value){
	return fdt_setprop_u32(tree,node,name,value);
}

static int add_modern(
	qcom_qmp_usbc_test*test,const char*name,const char*compatible
){
	static const char pipe_name[]="usb3_phy_pipe_clk_src";
	int node=fdt_add_subnode(test->tree,0,name);
	uint32_t reg[]={cpu_to_fdt32(TEST_BASE),cpu_to_fdt32(TEST_SIZE)};
	if(node<0||fdt_setprop_string(test->tree,node,"compatible",compatible)||
	   fdt_setprop(test->tree,node,"reg",reg,sizeof(reg))||
	   set_prop_u32(test->tree,node,"#phy-cells",0)||
	   set_prop_u32(test->tree,node,"#clock-cells",0)||
	   fdt_setprop_string(test->tree,node,"clock-output-names",pipe_name)||
	   fdt_setprop_string(test->tree,node,"status","okay"))return EIO;
	return node;
}

static int add_legacy(qcom_qmp_usbc_test*test,const char*name){
	uint32_t reg[]={
		cpu_to_fdt32(TEST_BASE+0x200U),cpu_to_fdt32(0x200),
		cpu_to_fdt32(TEST_BASE+0x400U),cpu_to_fdt32(0x200),
		cpu_to_fdt32(TEST_BASE+0xc00U),cpu_to_fdt32(0x400),
		cpu_to_fdt32(TEST_BASE+0x600U),cpu_to_fdt32(0x200),
		cpu_to_fdt32(TEST_BASE+0x800U),cpu_to_fdt32(0x200),
		cpu_to_fdt32(TEST_BASE+0xa00U),cpu_to_fdt32(0x200),
	};
	int node,child;
	if((node=add_modern(test,name,"qcom,msm8998-qmp-usb3-phy"))<0)
		return node;
	if(fdt_delprop(test->tree,node,"reg"))return EIO;
	if((child=fdt_add_subnode(test->tree,node,"phy"))<0)return child;
	if(fdt_setprop(test->tree,child,"reg",reg,sizeof(reg))||
	   set_prop_u32(test->tree,child,"#phy-cells",0)||
	   fdt_setprop_string(test->tree,child,"status","okay"))return EIO;
	return node;
}

static int test_fixture(qcom_qmp_usbc_test*test){
	int node;
	test->tree=test->blob;
	if(fdt_create_empty_tree(test->blob,sizeof(test->blob)))return EIO;
	if(set_prop_u32(test->tree,0,"#address-cells",1)||
	   set_prop_u32(test->tree,0,"#size-cells",1))return EIO;
	if(add_modern(test,"usb3@c010000","qcom,msm8998-qmp-usb3-phy")<0)
		return EIO;
	if(add_modern(test,"usb3@c020000","qcom,sdm660-qmp-usb3-phy")<0)
		return EIO;
	if((node=add_legacy(test,"usb3@c030000"))<0)return node;
	if((node=fdt_add_subnode(test->tree,0,"unmatched"))<0||
	   fdt_setprop_string(test->tree,node,"compatible","qcom,unknown-phy")||
	   fdt_setprop_string(test->tree,node,"status","okay"))return EIO;
	if((node=fdt_add_subnode(test->tree,0,"no-clocks"))<0||
	   fdt_setprop_string(test->tree,node,"compatible",
		"qcom,msm8998-qmp-usb3-phy")||
	   set_prop_u32(test->tree,node,"#phy-cells",0)||
	   fdt_setprop_string(test->tree,node,"status","okay"))return EIO;
	return 0;
}

static void bind(qcom_qmp_usbc_test*test,device*dev,int node){
	*dev=(device){0};
	dev->of=(of_node){.fdt=&test->tree,.node=node};
	dev->res=&test->mem;
}

static void test_data_tables(qcom_qmp_usbc_test*test){
	const struct qmp_usbc_cfg*msm=&qmp_usbc_msm8998_cfg;
	const struct qmp_usbc_cfg*sdm=&qmp_usbc_sdm660_cfg;
	check(test,msm!=sdm,"publish a distinct configuration per SoC");
	check(test,strcmp(msm->name,sdm->name)!=0,
		"name the MSM8998 and SDM660 configurations separately");
	check(test,msm->serdes_tbl!=msm->tx_tbl&&msm->tx_tbl!=msm->rx_tbl&&
		msm->rx_tbl!=msm->pcs_tbl&&msm->serdes_tbl!=msm->pcs_tbl,
		"MSM8998 keeps four independent table sets");
	check(test,sdm->serdes_tbl!=sdm->rx_tbl&&sdm->tx_tbl!=sdm->rx_tbl&&
		sdm->pcs_tbl!=sdm->rx_tbl,
		"SDM660 RX data differs from the shared SerDes, TX and PCS data");
	check(test,msm->serdes_tbl!=sdm->serdes_tbl&&
		msm->tx_tbl!=sdm->tx_tbl&&msm->rx_tbl!=sdm->rx_tbl&&
		msm->pcs_tbl!=sdm->pcs_tbl,
		"assign the SoC-specific table sets to distinct configurations");
	check(test,msm->offsets->tx2&&msm->offsets->rx2&&
		sdm->offsets->tx2&&sdm->offsets->rx2,
		"both configurations expose the second TX and RX bank");
	check(test,msm->tx_lane_masks[0]==1&&msm->tx_lane_masks[1]==2&&
		msm->rx_lane_masks[0]==1&&msm->rx_lane_masks[1]==2&&
		sdm->tx_lane_masks[0]==1&&sdm->tx_lane_masks[1]==2,
		"both configurations address each bank with a distinct lane mask");
	check(test,msm->dual_lane&&sdm->dual_lane,
		"mark both configurations as dual-lane PHYs");
	check(test,msm->serdes_tbl_num&&msm->tx_tbl_num&&msm->rx_tbl_num&&
		msm->pcs_tbl_num&&sdm->serdes_tbl_num&&sdm->tx_tbl_num&&
		sdm->rx_tbl_num&&sdm->pcs_tbl_num,
		"populate every initialization table with entries");
	check(test,msm->num_resets==2&&sdm->num_resets==2&&
		msm->num_vregs==2&&sdm->num_vregs==2,
		"record the reset and supply lists for both configurations");
}

static void test_cfg_match(qcom_qmp_usbc_test*test){
	int node;
	check(test,qmp_usbc_cfg_for_compatible("qcom,msm8998-qmp-usb3-phy")==
		&qmp_usbc_msm8998_cfg,"match the MSM8998 compatible");
	check(test,qmp_usbc_cfg_for_compatible("qcom,sdm660-qmp-usb3-phy")==
		&qmp_usbc_sdm660_cfg,"match the SDM660 compatible");
	check(test,!qmp_usbc_cfg_for_compatible("qcom,qcm2290-qmp-usb3-phy"),
		"do not claim the unported QCM2290 compatible");
	node=fdt_path_offset(test->tree,"/usb3@c010000");
	check(test,qmp_usbc_cfg_for_node(test->tree,node)==&qmp_usbc_msm8998_cfg,
		"resolve the MSM8998 configuration from a real node");
	node=fdt_path_offset(test->tree,"/usb3@c020000");
	check(test,qmp_usbc_cfg_for_node(test->tree,node)==&qmp_usbc_sdm660_cfg,
		"resolve the SDM660 configuration from a real node");
	node=fdt_path_offset(test->tree,"/unmatched");
	check(test,!qmp_usbc_cfg_for_node(test->tree,node),
		"reject an unmatched PHY compatible");
}

static void test_modern_binding(qcom_qmp_usbc_test*test){
	qcom_qmp_usbc qmp={0};
	of_node lane;
	int node=fdt_path_offset(test->tree,"/usb3@c010000");
	bind(test,&test->dev,node);
	qmp.dev=&test->dev;
	qmp.cfg=&qmp_usbc_msm8998_cfg;
	check(test,!qmp_usbc_find_legacy_child(&qmp)&&!qmp.legacy,
		"treat a node without a child PHY as the modern layout");
	check(test,!qmp_usbc_parse_modern(&qmp)&&!qmp_usbc_validate(&qmp),
		"parse and validate the modern contiguous layout");
	check(test,qmp.base==test->regs&&qmp.base_length==TEST_SIZE&&
		qmp.serdes==test->regs&&qmp.tx[0]==test->regs+0x200&&
		qmp.rx[0]==test->regs+0x400&&qmp.tx[1]==test->regs+0x600&&
		qmp.rx[1]==test->regs+0x800&&qmp.pcs_misc==test->regs+0xa00&&
		qmp.pcs==test->regs+0xc00,
		"derive every modern register view from the declared offsets");
	check(test,!qmp_usbc_lane_node(&qmp,&lane)&&lane.node==node&&
		lane.fdt==&test->tree,
		"expose the modern controller node as the PHY provider");
}

static void test_legacy_binding(qcom_qmp_usbc_test*test){
	qcom_qmp_usbc qmp={0};
	of_node lane;
	int node=fdt_path_offset(test->tree,"/usb3@c030000");
	int child=fdt_path_offset(test->tree,"/usb3@c030000/phy");
	bind(test,&test->dev,node);
	qmp.dev=&test->dev;
	qmp.cfg=&qmp_usbc_msm8998_cfg;
	check(test,!qmp_usbc_find_legacy_child(&qmp)&&qmp.legacy&&
		qmp.provider_node.node==child,
		"find the legacy child PHY below its SerDes parent");
	check(test,!qmp_usbc_parse_legacy(&qmp)&&!qmp_usbc_validate(&qmp),
		"parse and validate the legacy six-range layout");
	check(test,qmp.serdes==test->regs&&qmp.tx[0]==test->regs+0x200&&
		qmp.rx[0]==test->regs+0x400&&qmp.pcs==test->regs+0xc00&&
		qmp.tx[1]==test->regs+0x600&&qmp.rx[1]==test->regs+0x800&&
		qmp.pcs_misc==test->regs+0xa00,
		"map all six legacy ranges without confusing them with the parent");
	check(test,!qmp_usbc_lane_node(&qmp,&lane)&&lane.node==child,
		"expose the legacy child node as the PHY provider");
}

static int copy_cfg(struct qmp_usbc_cfg*out,const struct qmp_usbc_cfg*in){
	memcpy(out,in,sizeof(*out));
	return 0;
}

static void test_rejects(qcom_qmp_usbc_test*test){
	static const struct qmp_usbc_init_tbl bad_table[]={
		{.offset=0xffe,.val=0,.name="bad"},
	};
	struct qmp_usbc_offsets bad_offsets;
	struct qmp_usbc_cfg bad;
	qcom_qmp_usbc qmp={0};
	int node=fdt_path_offset(test->tree,"/usb3@c010000");
	bind(test,&test->dev,node);
	qmp.dev=&test->dev;
	copy_cfg(&bad,&qmp_usbc_msm8998_cfg);
	bad_offsets=*bad.offsets;
	bad_offsets.pcs=0x2000;
	bad.offsets=&bad_offsets;
	qmp.cfg=&bad;
	check(test,qmp_usbc_parse_modern(&qmp)==ERANGE,
		"reject a PCS window beyond the mapped resource");
	copy_cfg(&bad,&qmp_usbc_msm8998_cfg);
	bad_offsets=*bad.offsets;
	bad_offsets.tx2=bad_offsets.rx;
	bad.offsets=&bad_offsets;
	qmp.cfg=&bad;
	check(test,qmp_usbc_parse_modern(&qmp)==EINVAL,
		"reject duplicate or unordered register offsets");
	copy_cfg(&bad,&qmp_usbc_msm8998_cfg);
	bad.tx_tbl=bad_table;
	bad.tx_tbl_num=ARRAY_SIZE(bad_table);
	qmp.cfg=&bad;
	qmp.legacy=false;
	qmp.base=NULL;
	check(test,!qmp_usbc_parse_modern(&qmp)&&
		qmp_usbc_validate(&qmp)==ERANGE,
		"reject an initialization entry outside the TX window");
	qmp.cfg=&qmp_usbc_msm8998_cfg;
	check(test,!qmp_usbc_parse_modern(&qmp),
		"restore a valid modern layout before PHY cell checks");
	check(test,!set_prop_u32(test->tree,node,"#phy-cells",1)&&
		qmp_usbc_validate(&qmp)==EINVAL,
		"reject a PHY cell count the driver cannot resolve");
	check(test,!fdt_delprop(test->tree,node,"#phy-cells")&&
		qmp_usbc_validate(&qmp)==EINVAL,
		"reject a provider without a PHY cell count");
	set_prop_u32(test->tree,node,"#phy-cells",0);
}

static void test_clock_dependencies(qcom_qmp_usbc_test*test){
	qcom_qmp_usbc qmp={0};
	int node=fdt_path_offset(test->tree,"/usb3@c010000");
	int no_clocks=fdt_path_offset(test->tree,"/no-clocks");
	bind(test,&test->dev,node);
	qmp.dev=&test->dev;
	qmp.provider_node=test->dev.of;
	check(test,!qmp_usbc_register_pipe_clock(&qmp)&&
		qmp.pipe_clk_provider_registered,
		"publish the 125 MHz pipe clock from clock-output-names");
	qmp_usbc_unregister_pipe_clock(&qmp);
	check(test,!qmp.pipe_clk_provider_registered&&!qmp.pipe_clk_name,
		"unwind the pipe clock provider and its name");
	check(test,!set_prop_u32(test->tree,node,"#clock-cells",1)&&
		qmp_usbc_register_pipe_clock(&qmp)==EINVAL,
		"reject a pipe clock provider with a non-zero cell count");
	set_prop_u32(test->tree,node,"#clock-cells",0);
	check(test,!fdt_delprop(test->tree,node,"clock-output-names")&&
		qmp_usbc_register_pipe_clock(&qmp)==ENOENT,
		"reject a pipe clock provider without an output name");
	fdt_setprop_string(test->tree,node,"clock-output-names",
		"usb3_phy_pipe_clk_src");
	bind(test,&test->dev,no_clocks);
	qmp.dev=&test->dev;
	qmp.num_clks=0;
	check(test,qmp_usbc_get_clocks(&qmp)==EPROBE_DEFER,
		"defer when a required PHY clock supplier is absent");
}

static int qcom_qmp_usbc_selftest(void){
	static bool ran;
	static int result;
	qcom_qmp_usbc_test*test;
	if(ran)return result;
	ran=true;
	if(!(test=zalloc(sizeof(*test)))){
		result=ENOMEM;
		return result;
	}
	if((result=test_fixture(test))!=0)goto out;
	test->mem=(device_mem){
		.base=(uintptr_t)test->regs,
		.real=TEST_BASE,
		.length=TEST_SIZE,
	};
	test_data_tables(test);
	test_cfg_match(test);
	test_modern_binding(test);
	test_legacy_binding(test);
	test_rejects(test);
	test_clock_dependencies(test);
	log_info("=== Qualcomm QMP USB-C self test: %u passed, %u failed ===",
		test->passed,test->failed);
	result=test->failed?EIO:0;
out:
	free(test);
	return result;
}

REGISTER_DRIVER_SELFTEST(qcom_qmp_usbc,"qcom-qmp-usbc",
	"Qualcomm QMP USB-C PHY data and resource self test",
	qcom_qmp_usbc_selftest,SELFTEST_DEFAULT);
