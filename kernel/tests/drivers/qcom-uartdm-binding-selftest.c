// SPDX-License-Identifier: GPL-2.0-only
#define TAG "qcom-uartdm-binding-test"
#include<defines.h>
#include<libfdt.h>
#include<kernel/core/driver.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/serial/msm-uartdm-private.h"

#define QCOM_UARTDM_TEST_TREE_SIZE 2048U

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static bool add_serial(fdt tree,const char*name,const char*const*compatible,
	unsigned count){
	int parent=of_path_offset(tree,"/soc"),node;
	char buffer[128];
	size_t used=0;
	if(parent<0||(node=fdt_add_subnode(tree,parent,name))<0)return false;
	for(unsigned index=0;index<count;index++){
		size_t length=strlen(compatible[index])+1;
		if(used+length>sizeof(buffer))return false;
		memcpy(buffer+used,compatible[index],length);
		used+=length;
	}
	return fdt_setprop(tree,node,"compatible",buffer,used)==0;
}

static const driver*resolve(fdt tree,const char*name){
	int node=of_path_offset(tree,name);
	of_match*match=NULL;
	return node<0?NULL:driver_find_by_node(tree,node,&match);
}

static const of_match*resolve_match(fdt tree,const char*name){
	int node=of_path_offset(tree,name);
	of_match*match=NULL;
	if(node<0)return NULL;
	(void)driver_find_by_node(tree,node,&match);
	return match;
}

static int qcom_uartdm_binding_selftest(void){
	static uint8_t storage[QCOM_UARTDM_TEST_TREE_SIZE];
	static const char*const mainline[]={"qcom,msm8916-uart",
		"qcom,msm-uartdm-v1.4","qcom,msm-uartdm"};
	static const char*const legacy[]={"qcom,msm-uartdm-v1.1"};
	static const char*const unsupported[]={"qcom,msm-lsuart-v14"};
	static const char*const other[]={"arm,pl011"};
	fdt tree=storage;
	const driver*resolved;
	bool success=true;
	passed=failed=0;
	if(fdt_create_empty_tree(storage,sizeof(storage))||
	   fdt_add_subnode(tree,0,"soc")<0)return EIO;
	if(!add_serial(tree,"serial@1000",mainline,3)||
	   !add_serial(tree,"serial@2000",unsupported,1)||
	   !add_serial(tree,"serial@3000",other,1)||
	   !add_serial(tree,"serial@4000",legacy,1))return EIO;
	resolved=resolve(tree,"/soc/serial@1000");
	success=check(resolved&&!strcmp(resolved->id,"msm-uartdm"),
		"the mainline UART compatible list binds the UARTDM driver");
	resolved=resolve(tree,"/soc/serial@2000");
	success=check(!resolved||strcmp(resolved->id,"msm-uartdm"),
		"do not claim the unsupported qcom,msm-lsuart-v14 compatible")&&success;
	resolved=resolve(tree,"/soc/serial@3000");
	success=check(!resolved||strcmp(resolved->id,"msm-uartdm"),
		"an unrelated UART compatible is not claimed")&&success;
	const of_match*match=resolve_match(tree,"/soc/serial@1000");
	const uartdm_desc*v14=match?match->data:NULL;
	success=check(v14&&v14->version==UARTDM_1P4,
		"v1.4 compatibles select the UARTDM v1.4 descriptor")&&success;
	match=resolve_match(tree,"/soc/serial@4000");
	const uartdm_desc*v1=match?match->data:NULL;
	success=check(v1&&v1->version==UARTDM_1P1,
		"older UARTDM compatibles select the UARTDM v1.1 descriptor")&&success;
	log_info("Qualcomm UARTDM binding self test: %u passed, %u failed",
		passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_uartdm_binding,"qcom-uartdm-binding",
	"Qualcomm UARTDM compatible matching",
	qcom_uartdm_binding_selftest,SELFTEST_DEFAULT);
