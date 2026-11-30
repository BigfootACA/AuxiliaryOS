/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * The embedded machine descriptions against fixtures shaped like the live
 * device trees they are written for: what each one selects and resolves, and
 * that on another board with the same model and board id a described supply
 * powers nothing (docs/design/described-supplies.md 3.5).
 */

#define TAG "embedded-desc-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdio.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/core/of.h>
#include<kernel/firmware/machine-description.h>
#include<kernel/tests/selftest.h>

extern const uint8_t machine_embedded_data[];
extern const uint64_t machine_embedded_size;

#define BLOB 8192
static unsigned passed,failed;
static uint8_t live[BLOB] __attribute__((aligned(8)));
static fdt live_handle=live;

static bool check(bool ok,const char*name){
	if(ok){passed++;log_info("PASS: %s",name);}
	else{failed++;log_error("FAIL: %s",name);}
	return ok;
}

static int node(const char*path){return fdt_path_offset(live,path);}
static int add(const char*parent,const char*name){return fdt_add_subnode(live,node(parent),name);}

#define MODEL "Qualcomm Technologies, Inc. Kera MTP + WCN7750 + UFS2"
#define QUP "/soc/qcom,qupv3_2_geni_se@8c0000"
#define UART QUP "/uart@888000"
#define RAIL "/soc/rsc@17a00000/drv@2/rpmh-regulator-ldog2/vreg-pm_v6g-l2"

enum variant{FULL,NO_HALL,SHARED_RAIL,ALWAYS_ON_RAIL};

/*
 * A live tree with the vendor model and board id and the nodes the handheld's
 * description names: the second QUP UART beside another of its compatible,
 * the pinctrl-only power node, the hall switch, and the LDO the sensor DSP
 * votes, referenced only by the OCP notifier, which no driver binds.
 */
static int build(enum variant v){
	const fdt32_t board_id[2]={cpu_to_fdt32(0x10008),cpu_to_fdt32(0x01)};
	int n;
	if(fdt_create_empty_tree(live,BLOB))return EIO;
	if(fdt_setprop_string(live,0,"model",MODEL)||
		fdt_setprop(live,0,"qcom,board-id",board_id,sizeof(board_id))||
		fdt_setprop_string(live,0,"compatible","qcom,kera-mtp"))return EIO;
	add("/","soc");
	add("/soc","qcom,qupv3_2_geni_se@8c0000");
	n=add(QUP,"uart@888000");
	if(n<0||fdt_setprop_string(live,n,"compatible","qcom,msm-geni-serial-hs"))return EIO;
	n=add(QUP,"qcom,qup_uart@894000");
	if(n<0||fdt_setprop_string(live,n,"compatible","qcom,msm-geni-serial-hs"))return EIO;
	n=add("/soc","mcu_power_ctrl");
	if(n<0||fdt_setprop_string(live,n,"compatible","mcu-power-ctrl")||
		fdt_setprop(live,node("/soc/mcu_power_ctrl"),"pinctrl-names","default\0sleep",14))return EIO;
	if(v!=NO_HALL){
		n=add("/soc","hall@0");
		if(n<0||fdt_setprop_string(live,n,"compatible","qcom,hall-switch"))return EIO;
	}
	add("/soc","rsc@17a00000");
	add("/soc/rsc@17a00000","drv@2");
	n=add("/soc/rsc@17a00000/drv@2","rpmh-regulator-ldog2");
	if(n<0||fdt_setprop_string(live,n,"compatible","qcom,rpmh-vrm-regulator"))return EIO;
	n=node("/soc/rsc@17a00000/drv@2/rpmh-regulator-ldog2");
	if(fdt_setprop_string(live,n,"qcom,resource-name","ldog2")||
		fdt_setprop_string(live,node("/soc/rsc@17a00000/drv@2/rpmh-regulator-ldog2"),"qcom,regulator-type","pmic5-ldo"))
		return EIO;
	n=add("/soc/rsc@17a00000/drv@2/rpmh-regulator-ldog2","vreg-pm_v6g-l2");
	if(n<0||fdt_setprop_string(live,n,"regulator-name","pm_v6g_l2")||
		fdt_setprop_u32(live,node(RAIL),"regulator-min-microvolt",1080000)||
		fdt_setprop_u32(live,node(RAIL),"regulator-max-microvolt",2000000)||
		fdt_setprop_u32(live,node(RAIL),"phandle",0x317))return EIO;
	if(v==ALWAYS_ON_RAIL&&fdt_setprop(live,node(RAIL),"regulator-always-on",NULL,0))return EIO;
	n=add("/soc","regulator-ocp-notifier");
	if(n<0||fdt_setprop_string(live,n,"compatible","qcom,regulator-ocp-notifier")||
		fdt_setprop_u32(live,node("/soc/regulator-ocp-notifier"),"periph-6c2-supply",0x317))return EIO;
	if(v==SHARED_RAIL){
		/* A node a driver binds (arm,pl011 is registered) also takes the rail. */
		n=add("/soc","uart-user");
		if(n<0||fdt_setprop_string(live,n,"compatible","arm,pl011")||
			fdt_setprop_u32(live,node("/soc/uart-user"),"vdd-supply",0x317))return EIO;
	}
	return 0;
}

static of_node live_node(const char*path){return (of_node){.fdt=&live_handle,.node=node(path)};}

static bool activate(enum variant v){
	if(build(v))return false;
	return !machine_description_test_activate(machine_embedded_data,machine_embedded_size,live);
}

static int lid_supply(of_node*rail){
	of_node hall=live_node("/soc/hall@0");
	return machine_description_supply(&hall,"vdd",rail);
}

static int run_tests(void){
	passed=failed=0;
	of_node rail,uart;
	if(check(activate(FULL),"the embedded set selects a description for the handheld's model and board id")){
		uart=live_node(UART);
		check(machine_description_children(&uart,MACHINE_DESCRIPTION_BUS_SERDEV,NULL,0)==1,
			"the gamepad microcontroller is described under the second QUP UART");
		check(!lid_supply(&rail)&&rail.node==node(RAIL),"the hall switch's vdd is the sensor DSP's LDO");
	}
	/* Same model and board id, another board: nothing is powered. */
	if(check(activate(NO_HALL),"another board without a hall switch selects the same description")){
		of_node hall=live_node("/soc/hall@0");
		check(hall.node<0&&lid_supply(NULL)==ENOENT,"without a qcom,hall-switch node the lid entry describes nothing");
	}
	if(check(activate(SHARED_RAIL),"another board where a bound driver takes the same rail")){
		const char*state;
		of_node hall=live_node("/soc/hall@0");
		state=machine_description_supply_state(&hall,"vdd");
		check(lid_supply(NULL)==ENOENT&&state&&!strcmp(state,"rejected"),"a rail another driver uses is not described");
	}
	if(check(activate(ALWAYS_ON_RAIL),"another board where the rail is always-on")){
		check(lid_supply(NULL)==ENOENT,"an always-on rail is not described");
	}
	machine_description_test_activate(NULL,0,NULL);
	log_info("embedded description self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(embedded_description,"embedded-description","embedded machine descriptions on their fixtures",run_tests,SELFTEST_DEFAULT);
