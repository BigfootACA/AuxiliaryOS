/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "boot-serial-test"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<kernel/core/boot.h>
#include<kernel/core/log.h>
#include<kernel/core/driver.h>
#include<kernel/tests/selftest.h>

static unsigned passed,failed;
static unsigned warnings;

static bool capture_warning(log_level level,const char*text,size_t length,void*data){
	(void)text;
	(void)length;
	(void)data;
	if(level==LOG_WARNING)warnings++;
	return true;
}

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static int add_node(void*tree,int parent,const char*name,const char*compatible){
	int node=fdt_add_subnode(tree,parent,name);
	if(node<0)return node;
	return fdt_setprop_string(tree,node,"compatible",compatible);
}

static int boot_serial_ramoops_selftest(void){
	void*tree=calloc(1,8192),*empty=calloc(1,4096);
	int reserved,other,node;
	passed=failed=0;
	if(!check(tree&&empty,"allocate in-memory device trees"))goto done;
	if(!check(!fdt_create_empty_tree(tree,8192),"build a test device tree"))goto done;
	if(!check((reserved=fdt_add_subnode(tree,0,"reserved-memory"))>=0,
		  "add the standard reserved-memory node"))goto done;
	if(!check((other=fdt_add_subnode(tree,reserved,"ramoops-container"))>=0,
		  "add a container without a compatible string"))goto done;
	if(!check(!add_node(tree,other,"ramoops@a0000000","qcom,ramoops"),
		  "add a nested qcom ramoops record"))goto done;
	if(!check(!add_node(tree,reserved,"ramoops@b0000000","ramoops"),
		  "add a direct generic ramoops record"))goto done;
	if(!check(!fdt_setprop_u32(tree,of_path_offset(tree,"/reserved-memory/ramoops@b0000000"),
				  "console-size",0x40000),
		  "give the direct record a console zone"))goto done;
	node=-1;
	if(check(!boot_serial_find_ramoops(tree,0,&node),
		 "find a ramoops record below reserved-memory")){
		check(node==of_path_offset(tree,"/reserved-memory/ramoops@b0000000"),
		      "prefer the record with a console zone");
	}
	if(!check(!fdt_setprop_string(tree,of_path_offset(tree,"/reserved-memory/ramoops@b0000000"),
				     "status","disabled"),
		  "disable the console record"))goto done;
	node=-1;
	if(check(!boot_serial_find_ramoops(tree,0,&node),
		 "fall back to an enabled record without a console zone")){
		check(node==of_path_offset(tree,"/reserved-memory/ramoops-container/ramoops@a0000000"),
		      "skip disabled records and descend into containers");
	}
	if(!check(!fdt_setprop_string(tree,of_path_offset(tree,"/reserved-memory/ramoops-container/ramoops@a0000000"),
				     "status","disabled"),
		  "disable the remaining record"))goto done;
	check(boot_serial_find_ramoops(tree,0,&node)==ENOENT,
	      "report no ramoops when every record is disabled");
	if(!check(!add_node(tree,0,"ramoops","ramoops"),
		  "add a matching node outside reserved-memory"))goto done;
	check(boot_serial_find_ramoops(tree,0,&node)==ENOENT,
	      "ignore a ramoops-compatible node outside reserved-memory");
	if(!check(!fdt_create_empty_tree(empty,4096),"build a tree without reserved-memory"))goto done;
	check(boot_serial_find_ramoops(empty,0,&node)==ENOENT,
	      "report no ramoops without a reserved-memory node");
	check(boot_serial_find_ramoops(NULL,0,&node)==EINVAL,
	      "reject a missing device tree");
	check(boot_serial_find_ramoops(tree,-1,&node)==EINVAL,
	      "reject an invalid root offset");
	check(boot_serial_find_ramoops(tree,0,NULL)==EINVAL,
	      "reject a missing result pointer");
	check(boot_serial_ramoops_path("/soc/qcom_ramoops"),
	      "recognise a vendor boot serial path naming ramoops");
	check(boot_serial_ramoops_path("/reserved-memory/ramoops@b0000000"),
	      "recognise an exact ramoops node path");
	check(boot_serial_ramoops_path("ramoops"),
	      "recognise an alias naming ramoops");
	check(!boot_serial_ramoops_path("/soc/serial@a84000")&&
	      !boot_serial_ramoops_path("/soc/no-such-device")&&
	      !boot_serial_ramoops_path(NULL)&&!boot_serial_ramoops_path(""),
	      "do not divert unrelated or empty boot serial paths");
	{
		static const driver ramoops_driver={.id="ramoops"};
		static const driver uart_driver={.id="uart"};
		device ramoops={.driver=&ramoops_driver};
		device uart={.driver=&uart_driver};
		log_backend*backend;
		strlcpy(ramoops.id,"ramoops@b0000000",sizeof(ramoops.id));
		strlcpy(uart.id,"uart@a84000",sizeof(uart.id));
		warnings=0;
		backend=log_register_flush_cb_no_replay(
			"boot-serial-outcome-test",LOG_WARNING,capture_warning,NULL);
		if(!check(backend!=NULL,"capture boot serial probe warnings"))goto done;
		boot_serial_report_probe_failure(&ramoops,ENODEV);
		boot_serial_report_probe_failure(&uart,EPROBE_DEFER);
		check(!warnings,"keep expected ramoops absence and deferral quiet");
		boot_serial_report_probe_failure(&uart,ENODEV);
		boot_serial_report_probe_failure(&ramoops,EIO);
		check(warnings==2,"keep unexpected boot serial failures visible");
		(void)log_unregister_flush_cb(backend);
	}
	log_info("Boot serial ramoops self test: %u passed, %u failed",passed,failed);
done:
	free(empty);
	free(tree);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(boot_serial_ramoops,"boot-serial-ramoops",
	"Boot serial fallback to a reserved-memory ramoops record",
	boot_serial_ramoops_selftest,SELFTEST_DEFAULT);
