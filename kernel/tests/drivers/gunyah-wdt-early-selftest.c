/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "gunyah-wdt-early-test"
#include"../../drivers/soc/firmware/qcom-scm/scm-state.h"
#include<kernel/tests/selftest.h>
#include<kernel/core/of-tree.h>
#include<kernel/core/reboot.h>
#include<kernel/soc/watchdog.h>
#include<kernel/task/task-api.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<smccc.h>
#include<libfdt.h>
#ifdef CONFIG_WATCHDOG_QCOM
#include"../../drivers/watchdog/gunyah-wdt-internal.h"
#endif

#define GH_STATUS 0x86000006U
#define GH_CONTROL 0x86000005U
#define GH_PING 0x86000007U
#define GH_SET_TIME 0x86000008U

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static void*tree_new(void){
	void*blob=zalloc(16384);
	if(!blob)return NULL;
	if(fdt_create_empty_tree(blob,16384)){
		free(blob);
		return NULL;
	}
	return blob;
}

static void tree_psci(void*tree,const char*method){
	int node=fdt_add_subnode(tree,fdt_path_offset(tree,"/"),"psci");
	fdt_setprop_string(tree,node,"compatible","arm,psci-1.0");
	fdt_setprop_string(tree,node,"method",method);
}

static void tree_node(void*tree,const char*name,const char*compatible){
	int node=fdt_add_subnode(tree,fdt_path_offset(tree,"/"),name);
	fdt_setprop_string(tree,node,"compatible",compatible);
}

#ifdef CONFIG_WATCHDOG_QCOM
static struct{
	unsigned calls[4];
	unsigned order[8];
	unsigned count;
	uint32_t time1,time2;
	uint32_t control_args[4];
	unsigned control_count;
	unsigned disable_calls;
	int status_error;
	int set_time_error;
}gunyah_mock;

static int gunyah_mock_smc(uint32_t func,uint32_t arg1,uint32_t arg2,uint64_t*elapsed_ms){
	if(gunyah_mock.count<ARRAY_SIZE(gunyah_mock.order))gunyah_mock.order[gunyah_mock.count++]=func;
	switch(func){
		case GH_STATUS:
			__atomic_fetch_add(&gunyah_mock.calls[0],1,__ATOMIC_RELAXED);
			if(elapsed_ms)*elapsed_ms=1234;
			return gunyah_mock.status_error;
		case GH_CONTROL:
			__atomic_fetch_add(&gunyah_mock.calls[1],1,__ATOMIC_RELAXED);
			if(arg1==2U)__atomic_fetch_add(&gunyah_mock.disable_calls,1,__ATOMIC_RELAXED);
			if(gunyah_mock.control_count<ARRAY_SIZE(gunyah_mock.control_args))
				gunyah_mock.control_args[gunyah_mock.control_count++]=arg1;
			break;
		case GH_SET_TIME:
			__atomic_fetch_add(&gunyah_mock.calls[2],1,__ATOMIC_RELAXED);
			gunyah_mock.time1=arg1;
			gunyah_mock.time2=arg2;
			return gunyah_mock.set_time_error;
		case GH_PING:
			__atomic_fetch_add(&gunyah_mock.calls[3],1,__ATOMIC_RELAXED);
			break;
		default:return EINVAL;
	}
	return 0;
}

static bool gunyah_dt_tests(void){
	void*empty=tree_new(),*hyp=tree_new(),*scm=tree_new(),*hvc=tree_new(),*nopsci=tree_new(),*other=tree_new();
	bool ok=empty&&hyp&&scm&&hvc&&nopsci&&other;
	if(!ok){
		free(empty),free(hyp),free(scm),free(hvc),free(nopsci),free(other);
		return check(false,"allocate DT fixtures for the Gunyah detection");
	}
	tree_psci(hyp,"smc");
	tree_node(hyp,"hypervisor","qcom,gunyah-hypervisor");
	tree_psci(scm,"smc");
	tree_node(scm,"scm","qcom,scm");
	tree_psci(hvc,"hvc");
	tree_node(hvc,"hypervisor","qcom,gunyah-hypervisor");
	tree_node(nopsci,"hypervisor","qcom,gunyah-hypervisor");
	tree_psci(other,"smc");
	tree_node(other,"timer","arm,armv8-timer");
	ok&=check(!gunyah_watchdog_dt_present(empty),"an empty tree has no Gunyah watchdog");
	ok&=check(gunyah_watchdog_dt_present(hyp),"a Gunyah hypervisor node with the SMC conduit selects the watchdog");
	ok&=check(gunyah_watchdog_dt_present(scm),"a Qualcomm SCM node with the SMC conduit selects the watchdog");
	ok&=check(!gunyah_watchdog_dt_present(hvc),"the HVC conduit never reaches the hypervisor watchdog by SMC");
	ok&=check(!gunyah_watchdog_dt_present(nopsci),"a tree without PSCI does not select the watchdog");
	ok&=check(!gunyah_watchdog_dt_present(other),"an unrelated tree does not select the watchdog");
	free(empty),free(hyp),free(scm),free(hvc),free(nopsci),free(other);
	return ok;
}

static bool gunyah_handoff_tests(void){
	void*hyp=tree_new();
	device_handoff_participant*participant;
	watchdog_device*wd;
	gunyah_watchdog_smc previous;
	unsigned disables;
	bool ok=hyp!=NULL;
	if(!ok)return check(false,"allocate a DT fixture for the Gunyah handoff window");
	tree_psci(hyp,"smc");
	tree_node(hyp,"hypervisor","qcom,gunyah-hypervisor");
	gunyah_watchdog_early_reset();
	previous=gunyah_watchdog_set_smc(gunyah_mock_smc);
	memzero(&gunyah_mock,sizeof(gunyah_mock));
	ok&=check(!gunyah_watchdog_early_arm_with(hyp,gunyah_mock_smc),
		"arm the watchdog early for the handoff window");
	participant=gunyah_watchdog_early_handoff();
	ok&=check(participant&&!gunyah_watchdog_early_handoff_register()&&participant->registered,
		"the early timer has a handoff participant before the supervisor exists");
	disables=gunyah_mock.disable_calls;
	ok&=check(participant&&participant->ops->stop(participant,NULL)==0&&
		gunyah_mock.disable_calls==disables+1&&!gunyah_watchdog_early_armed(),
		"a handoff before the supervisor takes over disables the early timer");
	ok&=check(participant&&participant->ops->stop(participant,NULL)==0&&
		gunyah_mock.disable_calls==disables+1,
		"a second handoff stop issues no further disable");
	gunyah_watchdog_early_reset();
	memzero(&gunyah_mock,sizeof(gunyah_mock));
	ok&=check(!gunyah_watchdog_early_arm_with(hyp,gunyah_mock_smc),
		"arm the watchdog early before a failing supervisor start");
	gunyah_mock.set_time_error=EIO;
	ok&=check(!gunyah_watchdog_early_hand_over(),
		"the hand-over registers the watchdog and its handoff participant");
	wd=watchdog_get("gunyah-wdt");
	if(wd){
		selftest_wait_while(!__atomic_load_n(&wd->supervisor_exited,__ATOMIC_ACQUIRE))task_msleep(10);
		ok&=check(!wd->running,"the supervisor fails to start the watchdog");
		disables=gunyah_mock.disable_calls;
		ok&=check(participant&&participant->registered&&participant->ops->stop(participant,NULL)==0&&
			gunyah_mock.disable_calls==disables+1,
			"a handoff after a failed supervisor start disables the early timer");
		ok&=check(!watchdog_stop(wd)&&!watchdog_unregister(wd),
			"the failed watchdog unregisters");
	}else ok&=check(false,"the hand-over registers gunyah-wdt for the failing start");
	gunyah_watchdog_early_reset();
	(void)gunyah_watchdog_set_smc(previous);
	free(hyp);
	return ok;
}

static bool gunyah_early_tests(void){
	void*hyp=tree_new(),*plain=tree_new();
	gunyah_watchdog_smc previous;
	watchdog_device*wd;
	device dev={0};
	bool ok=hyp&&plain;
	unsigned status;
	if(!ok){
		free(hyp),free(plain);
		return check(false,"allocate DT fixtures for the early Gunyah arm");
	}
	tree_psci(hyp,"smc");
	tree_node(hyp,"hypervisor","qcom,gunyah-hypervisor");
	tree_psci(plain,"smc");
	gunyah_watchdog_early_reset();
	previous=gunyah_watchdog_set_smc(gunyah_mock_smc);
	memzero(&gunyah_mock,sizeof(gunyah_mock));
	ok&=check(gunyah_watchdog_early_arm_with(plain,gunyah_mock_smc)==ENODEV&&
		!gunyah_watchdog_early_armed()&&!gunyah_mock.count,
		"a tree without the hypervisor leaves the watchdog alone");
	memzero(&gunyah_mock,sizeof(gunyah_mock));
	gunyah_mock.status_error=ENOTSUP;
	ok&=check(gunyah_watchdog_early_arm_with(hyp,gunyah_mock_smc)==ENODEV&&
		!gunyah_watchdog_early_armed()&&gunyah_mock.count==1,
		"an unimplemented status call reports no watchdog");
	memzero(&gunyah_mock,sizeof(gunyah_mock));
	ok&=check(!qcom_scm_state_get(false),"no SCM state is published before the early arm");
	ok&=check(!gunyah_watchdog_early_arm_with(hyp,gunyah_mock_smc)&&
		gunyah_watchdog_early_armed(),
		"the hypervisor watchdog is armed from the tree alone");
	ok&=check(gunyah_mock.count==4&&
		gunyah_mock.order[0]==GH_STATUS&&gunyah_mock.order[1]==GH_CONTROL&&
		gunyah_mock.order[2]==GH_SET_TIME&&gunyah_mock.order[3]==GH_CONTROL&&
		gunyah_mock.control_args[0]==2U&&gunyah_mock.control_args[1]==3U&&
		gunyah_mock.time1==32000U&&gunyah_mock.time2==32000U,
		"the early arm queries, disables, sets the longest time and enables");
	ok&=check(!gunyah_watchdog_early_arm_with(hyp,gunyah_mock_smc)&&gunyah_mock.count==4,
		"a second early arm issues no further calls");
	ok&=check(!watchdog_get("gunyah-wdt"),"the watchdog is not registered before the hand-over");
	ok&=check(!qcom_scm_state_get(false),"no SCM state exists when the watchdog hand-over runs");
	ok&=check(!gunyah_watchdog_early_hand_over(),"the hand-over registers the watchdog without SCM");
	wd=watchdog_get("gunyah-wdt");
	ok&=check(wd&&wd->registered,"the early hand-over registers gunyah-wdt");
	if(wd){
		selftest_wait_while(!__atomic_load_n(&wd->running,__ATOMIC_ACQUIRE))task_msleep(10);
		ok&=check(wd->running,"the supervisor starts and takes the timer over");
		status=__atomic_load_n(&gunyah_mock.calls[0],__ATOMIC_RELAXED);
		ok&=check(!gunyah_watchdog_register(&dev)&&watchdog_get("gunyah-wdt")==wd&&
			__atomic_load_n(&gunyah_mock.calls[0],__ATOMIC_RELAXED)==status,
			"a later SCM probe does not register or probe a second watchdog");
		ok&=check(!gunyah_watchdog_register(&dev)&&watchdog_get("gunyah-wdt")==wd,
			"a repeated SCM registration stays a no-op");
		ok&=check(wd->dev==&dev,"the SCM probe adopts the already registered watchdog");
		ok&=check(!watchdog_stop(wd)&&!watchdog_unregister(wd)&&!watchdog_get("gunyah-wdt"),
			"the early watchdog unregisters like any other");
	}
	gunyah_watchdog_early_reset();
	(void)gunyah_watchdog_set_smc(previous);
	free(hyp),free(plain);
	return ok;
}
#endif

typedef struct scm_fixture{
	qcom_scm_test_transport transport;
	uint32_t tcsr;
	unsigned count;
	unsigned writes;
}scm_fixture;

static uint64_t scm_smc_id(uint32_t service,uint32_t command){
	return ARM_SMCCC_CALL_VAL(ARM_SMCCC_FAST_CALL,ARM_SMCCC_SMC_64,
		ARM_SMCCC_OWNER_SIP,QCOM_SCM_SMC_FNID(service,command));
}

static void scm_fixture_smc(void*context,const uint64_t args[8],uint64_t result[4]){
	scm_fixture*fixture=context;
	fixture->count++;
	memzero(result,sizeof(uint64_t)*4U);
	if(args[0]==scm_smc_id(QCOM_SCM_SVC_INFO,QCOM_SCM_INFO_IS_CALL_AVAIL))result[1]=1;
	else if(args[0]==scm_smc_id(QCOM_SCM_SVC_IO,QCOM_SCM_IO_READ))result[1]=fixture->tcsr;
	else if(args[0]==scm_smc_id(QCOM_SCM_SVC_IO,QCOM_SCM_IO_WRITE)){
		fixture->tcsr=(uint32_t)args[3];
		fixture->writes++;
	}else if((args[0]&0xffffU)==QCOM_SCM_SMC_FNID(QCOM_SCM_SVC_BOOT,QCOM_SCM_BOOT_SDI_CONFIG))
		result[1]=1;
}

static bool scm_early_tests(void){
	uint8_t*blob=zalloc(65536);
	fdt tree;
	device dev={0};
	scm_fixture fixture={0};
	fdt32_t tuple[]={cpu_to_fdt32(2),cpu_to_fdt32(0x19000)};
	fdt32_t ranges[]={
		cpu_to_fdt32(0),cpu_to_fdt32(0x10000000),
		cpu_to_fdt32(0),cpu_to_fdt32(0x80000000),
		cpu_to_fdt32(0),cpu_to_fdt32(0x01000000),
	};
	fdt32_t reg[]={cpu_to_fdt32(0),cpu_to_fdt32(0x10000000),cpu_to_fdt32(0),cpu_to_fdt32(0x30000)};
	int root,soc,tcsr,node;
	qcom_scm_state*early;
	bool ok=true;
	if(!blob)return check(false,"allocate a DT fixture for the early SCM hook");
	tree=blob;
	if(fdt_create_empty_tree(blob,65536)){
		free(blob);
		return check(false,"create a DT fixture for the early SCM hook");
	}
	root=fdt_path_offset(tree,"/");
	fdt_setprop_u32(tree,root,"#address-cells",2);
	fdt_setprop_u32(tree,root,"#size-cells",2);
	soc=fdt_add_subnode(tree,root,"soc");
	fdt_setprop_u32(tree,soc,"#address-cells",2);
	fdt_setprop_u32(tree,soc,"#size-cells",2);
	fdt_setprop(tree,soc,"ranges",ranges,sizeof(ranges));
	tcsr=fdt_add_subnode(tree,soc,"tcsr@10000000");
	fdt_setprop_u32(tree,tcsr,"phandle",2);
	fdt_setprop_string(tree,tcsr,"compatible","syscon");
	fdt_setprop_string(tree,tcsr,"status","okay");
	fdt_setprop(tree,tcsr,"reg",reg,sizeof(reg));
	node=fdt_add_subnode(tree,root,"scm");
	fdt_setprop(tree,node,"qcom,dload-mode",tuple,sizeof(tuple));
	dev.of=(of_node){.fdt=&tree,.node=node};
	fixture.transport=(qcom_scm_test_transport){.context=&fixture,.smc=scm_fixture_smc};
	fixture.tcsr=0x8000003fU;
	ok&=check(!qcom_scm_state_get(false),"no SCM state is published before the early hook");
	ok&=check(!qcom_scm_early_state(),"the early hook is absent before it attaches");
	ok&=check(!qcom_scm_early_attach_with(&dev,&fixture.transport),
		"the early hook attaches from the device tree without an SCM probe");
	early=qcom_scm_early_state();
	ok&=check(early&&early->dload_address==0x80019000U&&
		early->convention==QCOM_SCM_CONVENTION_ARM_64&&!qcom_scm_state_get(false),
		"the early hook resolves the download-mode register and the call convention");
	ok&=check(early&&kern_reboot_notify_unregister(REBOOT_PRIO_PRE,qcom_scm_reboot,early)==0&&
		!kern_reboot_notify_register(REBOOT_PRIO_PRE,qcom_scm_reboot,early),
		"the reboot hook is registered without an SCM probe");
	if(early){
		qcom_scm_shutdown_state(early,&fixture.transport);
		ok&=check((fixture.tcsr&QCOM_SCM_DLOAD_MASK)==0&&fixture.writes==1U,
			"the early state clears the download-mode bits on shutdown");
	}
	qcom_scm_early_release();
	ok&=check(!qcom_scm_early_state()&&
		kern_reboot_notify_unregister(REBOOT_PRIO_PRE,qcom_scm_reboot,early)==ENOENT,
		"the early hook leaves the reboot chain once the SCM probe owns it");
	free(blob);
	return ok;
}

static int gunyah_wdt_early_selftest(void){
	passed=failed=0;
#ifdef CONFIG_WATCHDOG_QCOM
	(void)gunyah_dt_tests();
	(void)gunyah_early_tests();
	(void)gunyah_handoff_tests();
#endif
	(void)scm_early_tests();
	log_info("Gunyah watchdog and SCM early hooks self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(gunyah_wdt_early,"gunyah-wdt-early",
	"Gunyah watchdog early arm and SCM early download-mode hook",
	gunyah_wdt_early_selftest,SELFTEST_DEFAULT);
