/* SPDX-License-Identifier: GPL-2.0-only */
/* I2C PMIC nodes belong to an adapter this kernel owns. */

#define TAG "pmic-i2c-bus-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/tests/selftest.h>

static of_match pmic_i2c_test_bus_matches[]={
	{"test,i2c-bus",NULL},
	{NULL,NULL},
};

static driver pmic_i2c_test_bus_driver={
	.id="pmic-i2c-test-bus",
	.name="I2C PMIC matching test bus",
	.type=DRIVER_I2C_BUS,
	.of=pmic_i2c_test_bus_matches,
};
REGISTER_DRIVER(pmic_i2c_test_bus_driver);

static int pmic_i2c_test_node(fdt tree,int parent,const char*name,const char*compatible,uint32_t address){
	int node=fdt_add_subnode(tree,parent,name);
	if(node<0)return node;
	if(compatible&&fdt_setprop_string(tree,node,"compatible",compatible))return -FDT_ERR_NOSPACE;
	if(address!=UINT32_MAX&&fdt_setprop_u32(tree,node,"reg",address))return -FDT_ERR_NOSPACE;
	return node;
}

static int pmic_i2c_bus_selftest(void){
	uint64_t storage[256];
	fdt tree=storage;
	of_match*match=NULL;
	const driver*drv;
	int root,debug,bus,plain,i2c,r;
	if((r=fdt_create_empty_tree(tree,sizeof(storage)))<0)goto fail;
	root=of_path_offset(tree,"/");
	if(root<0||fdt_setprop_u32(tree,root,"#address-cells",1)||
		fdt_setprop_u32(tree,root,"#size-cells",1))goto fdt_fail;

	debug=pmic_i2c_test_node(tree,root,"debug-bus",NULL,UINT32_MAX);
	if(debug<0)goto fdt_fail;
	if(fdt_setprop_u32(tree,debug,"#address-cells",1)||
		fdt_setprop_u32(tree,debug,"#size-cells",0))goto fdt_fail;
	bus=pmic_i2c_test_node(tree,debug,"i2c@106",NULL,0x106);
	if(bus<0||fdt_setprop_u32(tree,bus,"#address-cells",1)||
		fdt_setprop_u32(tree,bus,"#size-cells",0)||
		fdt_setprop_string(tree,bus,"qcom,bus-type","i2c"))goto fdt_fail;
	if(pmic_i2c_test_node(tree,bus,"smb1501@68","qcom,i2c-pmic",0x68)<0)goto fdt_fail;

	plain=pmic_i2c_test_node(tree,root,"plain-bus","simple-bus",UINT32_MAX);
	if(plain<0||fdt_setprop_u32(tree,plain,"#address-cells",1)||
		fdt_setprop_u32(tree,plain,"#size-cells",0))goto fdt_fail;
	if(pmic_i2c_test_node(tree,plain,"pmic@69","qcom,i2c-pmic",0x69)<0)goto fdt_fail;

	i2c=pmic_i2c_test_node(tree,root,"i2c@9000","test,i2c-bus",0x9000);
	if(i2c<0||fdt_setprop_u32(tree,i2c,"#address-cells",1)||
		fdt_setprop_u32(tree,i2c,"#size-cells",0))goto fdt_fail;
	if(pmic_i2c_test_node(tree,i2c,"smb1501@68","qcom,i2c-pmic",0x68)<0)goto fdt_fail;

	if((drv=driver_find_by_node(tree,of_path_offset(tree,"/debug-bus/i2c@106/smb1501@68"),&match))){
		log_error("FAIL: glink debug bus claimed by %s",drv->id);
		return EIO;
	}
	if((drv=driver_find_by_node(tree,of_path_offset(tree,"/plain-bus/pmic@69"),&match))){
		log_error("FAIL: non-I2C bus claimed by %s",drv->id);
		return EIO;
	}
	if(!(drv=driver_find_by_node(tree,of_path_offset(tree,"/i2c@9000/smb1501@68"),&match))||strcmp(drv->id,"qcom-i2c-pmic")){
		log_error("FAIL: PMIC below an owned I2C adapter was not matched");
		return EIO;
	}
	log_info("I2C PMIC bus matching self test: debug and non-I2C buses rejected, owned adapter accepted");
	return 0;
fdt_fail:
	r=-FDT_ERR_NOSPACE;
fail:
	log_error("I2C PMIC bus matching self test: %s",fdt_strerror(r));
	return EIO;
}

REGISTER_DRIVER_SELFTEST(pmic_i2c_bus,"pmic-i2c-bus","I2C PMIC bus context matching",pmic_i2c_bus_selftest,SELFTEST_DEFAULT);
