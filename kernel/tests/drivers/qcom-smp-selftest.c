// SPDX-License-Identifier: GPL-2.0-only
#define TAG "qcom-smp-test"
#include<defines.h>
#include<errno.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/soc/cpu.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/soc/cpu/qcom-smp.h"

#define QCOM_SMP_TEST_TREE_SIZE 4096U

typedef struct qcom_smp_test_recorder{
	uint32_t offsets[8];
	uint32_t values[8];
	unsigned delays;
	unsigned writes;
	uint64_t woken;
	int wake_error;
}qcom_smp_test_recorder;

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static void qcom_smp_test_write(void*context,uint32_t offset,uint32_t value){
	qcom_smp_test_recorder*recorder=context;
	if(recorder->writes<ARRAY_SIZE(recorder->offsets)){
		recorder->offsets[recorder->writes]=offset;
		recorder->values[recorder->writes]=value;
	}
	recorder->writes++;
}

static void qcom_smp_test_delay(void*context,unsigned microseconds){
	qcom_smp_test_recorder*recorder=context;
	(void)microseconds;
	recorder->delays++;
}

static int qcom_smp_test_wake(void*context,uint64_t cpu_id){
	qcom_smp_test_recorder*recorder=context;
	recorder->woken=cpu_id;
	return recorder->wake_error;
}

static unsigned qcom_smp_test_event_sends;

static void qcom_smp_test_send_event(void){
	qcom_smp_test_event_sends++;
}

static bool qcom_smp_test_wake_dispatch(void){
	qcom_smp_test_event_sends=0;
	return check(!qcom_smp_wake_cpu(3U,qcom_smp_test_send_event)&&
		qcom_smp_test_event_sends==1,
		"wake an ACC CPU with one architecture event");
}

static bool qcom_smp_test_sequence(void){
	qcom_smp_test_recorder recorder={0};
	const qcom_smp_mmio_ops ops={
		.context=&recorder,.write=qcom_smp_test_write,
		.delay=qcom_smp_test_delay,.wake=qcom_smp_test_wake,
	};
	static const uint32_t expected[]={
		0x33U,0x10000001U,0x31U,0x39U,0x20038U,0x20008U,0x20088U,
	};
	bool success=true;
	if(qcom_cortex_a7_release(&ops,3U)||recorder.writes!=ARRAY_SIZE(expected)||
	   recorder.delays!=3U||recorder.woken!=3U){
		log_error("ACC sequence wrote %u values in %u delays",
			recorder.writes,recorder.delays);
		success=false;
	}else for(unsigned index=0;index<ARRAY_SIZE(expected);index++){
		if(recorder.values[index]!=expected[index]){
			log_error("ACC write %u was %#x, expected %#x",index,
				recorder.values[index],expected[index]);
			success=false;
		}
		if(recorder.offsets[index]!=(index==1?
		   QCOM_SMP_ACC_PWR_GATE_CTL:QCOM_SMP_ACC_CPU_PWR_CTL)){
			log_error("ACC write %u used offset %#x",index,recorder.offsets[index]);
			success=false;
		}
	}
	if(qcom_cortex_a7_release(NULL,0)!=EINVAL||
	   qcom_cortex_a7_release(&(qcom_smp_mmio_ops){0},0)!=EINVAL){
		log_error("incomplete ACC operations were accepted");
		success=false;
	}
	return check(success,"the release sequence matches the Linux Cortex-A7 path");
}

static bool qcom_smp_test_wake_failure(void){
	qcom_smp_test_recorder recorder={.wake_error=EIO};
	const qcom_smp_mmio_ops ops={
		.context=&recorder,.write=qcom_smp_test_write,
		.delay=qcom_smp_test_delay,.wake=qcom_smp_test_wake,
	};
	bool success=qcom_cortex_a7_release(&ops,3U)==0&&recorder.writes==7U&&
		recorder.woken==3U&&recorder.values[6]==0x20088U;
	return check(success,
		"a failed wake notification does not undo a powered core");
}

typedef struct qcom_smp_boot_addr_test{
	unsigned calls;
	int results[2];
	uint64_t entry;
}qcom_smp_boot_addr_test;

static qcom_smp_boot_addr_test*qcom_smp_boot_addr_fixture;

static int qcom_smp_test_set_boot_addr(uint64_t entry){
	qcom_smp_boot_addr_fixture->entry=entry;
	return qcom_smp_boot_addr_fixture->results[
		qcom_smp_boot_addr_fixture->calls++
	];
}

static bool qcom_smp_test_boot_addr_retry(void){
	qcom_smp_boot_addr_test fixture={.results={EPROBE_DEFER,0}};
	bool ready=false,ready_after_defer,ready_after_retry;
	qcom_smp_boot_addr_fixture=&fixture;
	int first=qcom_smp_prepare_cold_boot(&ready,0x12340000U,
		qcom_smp_test_set_boot_addr);
	ready_after_defer=ready;
	int second=qcom_smp_prepare_cold_boot(&ready,0x12340000U,
		qcom_smp_test_set_boot_addr);
	ready_after_retry=ready;
	int third=qcom_smp_prepare_cold_boot(&ready,0x12340000U,
		qcom_smp_test_set_boot_addr);
	qcom_smp_boot_addr_fixture=NULL;
	return check(first==EPROBE_DEFER&&!ready_after_defer&&second==0&&
		ready_after_retry&&ready&&third==0&&
		fixture.calls==2&&fixture.entry==0x12340000U,
		"retry cold-boot registration after SCM defers once");
}

static bool qcom_smp_test_acc_tree(void){
	static uint8_t storage[QCOM_SMP_TEST_TREE_SIZE];
	fdt tree;
	int cpu_node,acc_node;
	of_node cpu_of;
	uint64_t base=0,size=0;
	bool success=true;
	if(fdt_create_empty_tree(storage,sizeof(storage)))return false;
	tree=storage;
	if((cpu_node=fdt_add_subnode(tree,0,"cpu@0"))<0||
	   (acc_node=fdt_add_subnode(tree,0,"acc"))<0||
	   (cpu_node=of_path_offset(tree,"/cpu@0"))<0||
	   (acc_node=of_path_offset(tree,"/acc"))<0)return false;
	fdt32_t reg[4]={cpu_to_fdt32(0x0b088000),
		cpu_to_fdt32(0),cpu_to_fdt32(0x1000),cpu_to_fdt32(0)};
	if(fdt_setprop_string(tree,cpu_node,"device_type","cpu")||
	   fdt_setprop_string(tree,cpu_node,"enable-method","psci")||
	   fdt_setprop_u32(tree,acc_node,"phandle",1U)||
	   fdt_setprop_u32(tree,cpu_node,"qcom,acc",1U)||
	   fdt_setprop(tree,acc_node,"reg",reg,sizeof(reg))||
	   fdt_setprop_string(tree,acc_node,"compatible","qcom,kpss-acc-v2")||
	   (cpu_node=of_path_offset(tree,"/cpu@0"))<0||
	   (acc_node=of_path_offset(tree,"/acc"))<0)return false;
	cpu_of=(of_node){.fdt=&tree,.node=cpu_node};
	if(qcom_smp_resolve_acc(&cpu_of,&base,&size)||base!=0x0b088000U||size!=0x1000U){
		log_error("mainline-shaped ACC mapping resolved to %#llx/%#llx",
			(unsigned long long)base,(unsigned long long)size);
		success=false;
	}
	if(fdt_delprop(tree,cpu_node,"qcom,acc")||
	   qcom_smp_resolve_acc(&cpu_of,&base,&size)!=ENOENT){
		log_error("a CPU without an ACC phandle was accepted");
		success=false;
	}
	if((acc_node=of_path_offset(tree,"/acc"))<0)return false;
	fdt32_t short_reg[3]={cpu_to_fdt32(0),cpu_to_fdt32(0x0b088000),
		cpu_to_fdt32(0)};
	if(fdt_setprop_u32(tree,cpu_node,"qcom,acc",1U)||
	   (acc_node=of_path_offset(tree,"/acc"))<0||
	   fdt_setprop(tree,acc_node,"reg",short_reg,sizeof(short_reg))||
	   qcom_smp_resolve_acc(&cpu_of,&base,&size)!=ERANGE){
		log_error("a short ACC resource was accepted");
		success=false;
	}
	return check(success,"qcom,acc resolves the vendor/mainline ACC resource");
}

static bool qcom_smp_test_vendor_binding(void){
	static uint8_t storage[QCOM_SMP_TEST_TREE_SIZE];
	fdt tree;
	int cpus_node,cpu_node,len;
	const char*method;
	cpu_ops*ops;
	fdt32_t reg[2]={cpu_to_fdt32(0),cpu_to_fdt32(0)};
	bool success;
	if(fdt_create_empty_tree(storage,sizeof(storage)))return false;
	tree=storage;
	if((cpus_node=fdt_add_subnode(tree,0,"cpus"))<0||
	   (cpu_node=fdt_add_subnode(tree,cpus_node,"cpu@0"))<0)return false;
	len=0;
	if(fdt_setprop_string(tree,cpu_node,"device_type","cpu")||
	   fdt_setprop(tree,cpu_node,"reg",reg,sizeof(reg))||
	   fdt_setprop_string(tree,cpu_node,"enable-method","qcom,arm-cortex-acc"))
		return false;
	method=fdt_stringlist_get(tree,cpu_node,"enable-method",0,&len);
	ops=method?cpu_ops_lookup(method):NULL;
	success=method&&len>0&&ops&&ops->cpu_init&&ops->cpu_on;
	success=check(success,
		"the vendor enable-method resolves to the Cortex-A7 CPU backend");
	ops=cpu_ops_lookup("qcom,msm8916-smp");
	success=check(ops&&ops->cpu_on,
		"the mainline non-PSCI binding still resolves")&&success;
	success=check(!cpu_ops_lookup("qcom,kpss-acc-v2"),
		"the unimplemented KPSS-v2 sequence is not advertised")&&success;
	return success;
}

static int qcom_smp_selftest(void){
	passed=failed=0;
	(void)qcom_smp_test_sequence();
	(void)qcom_smp_test_wake_failure();
	(void)qcom_smp_test_wake_dispatch();
	(void)qcom_smp_test_boot_addr_retry();
	(void)qcom_smp_test_acc_tree();
	(void)qcom_smp_test_vendor_binding();
	log_info("Qualcomm non-PSCI SMP self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_smp,"qcom-smp",
	"Qualcomm non-PSCI Cortex-A7 secondary CPU bring-up",
	qcom_smp_selftest,SELFTEST_DEFAULT);
