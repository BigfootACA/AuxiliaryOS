/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Gunyah hypervisor watchdog, as Linux gunyah_wdt.c: not hardware but an SMCCC
 * vendor-hypervisor service. Qualcomm SCM registers it, there is no DT node.
 */

#define TAG "gunyah-wdt"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/soc/watchdog.h>
#include<smccc.h>
#include<kernel/core/cmdline.h>
#include"gunyah-wdt-internal.h"

#define GUNYAH_WDT_CALL(func) ARM_SMCCC_CALL_VAL(ARM_SMCCC_FAST_CALL,ARM_SMCCC_SMC_32,ARM_SMCCC_OWNER_VENDOR_HYP,(func))
#define GUNYAH_WDT_CONTROL  GUNYAH_WDT_CALL(0x0005U)
#define GUNYAH_WDT_STATUS   GUNYAH_WDT_CALL(0x0006U)
#define GUNYAH_WDT_PING     GUNYAH_WDT_CALL(0x0007U)
#define GUNYAH_WDT_SET_TIME GUNYAH_WDT_CALL(0x0008U)
/* Bit 1 is reserved and always set; bit 0 enables. */
#define GUNYAH_WDT_CTRL_ENABLE  (BIT(1)|BIT(0))
#define GUNYAH_WDT_CTRL_DISABLE BIT(1)
/* The hypervisor reserves times above 0x8000 ms. */
#define GUNYAH_WDT_MAX_TIMEOUT  32U
#define GUNYAH_WDT_TIMEOUT      15U

static watchdog_device gunyah_wdt;
static bool gunyah_early_armed;
static gunyah_watchdog_effective_state gunyah_wdt_state=GUNYAH_WATCHDOG_STATE_UNKNOWN;

static const char*gunyah_wdt_call_name(uint32_t func,uint32_t arg1){
	if(func==GUNYAH_WDT_CONTROL){
		if(arg1==GUNYAH_WDT_CTRL_DISABLE)return "disable";
		if(arg1==GUNYAH_WDT_CTRL_ENABLE)return "enable";
	}
	if(func==GUNYAH_WDT_SET_TIME)return "set_time";
	if(func==GUNYAH_WDT_PING)return "ping";
	if(func==GUNYAH_WDT_STATUS)return "status";
	return "unknown";
}

static bool gunyah_wdt_disabled;

/* gunyah_wdt.disable=1: leave the hypervisor watchdog as the previous OS left it (kexec diagnostics). */
REGISTER_CMDLINE(gunyah_wdt_disable){
	.key="gunyah_wdt.disable=",.type=cmd_cb_bool,
	.target.boolean=&gunyah_wdt_disabled,.val_len=sizeof(gunyah_wdt_disabled),
};

static int gunyah_wdt_smc_real(uint32_t func,uint32_t arg1,uint32_t arg2,uint64_t*elapsed_ms){
	arm_smccc_res res;
	int result;
	arm_smccc_smc(func,arg1,arg2,0,0,0,0,0,&res);
	if(elapsed_ms)*elapsed_ms=res.a2;
	if(!res.a0){
		if(func==GUNYAH_WDT_PING)return 0;
		log_debug("Gunyah watchdog SMC %s %#x(%#x,%#x) returned a0=0",
			gunyah_wdt_call_name(func,arg1),func,arg1,arg2);
		return 0;
	}
	result=(int32_t)res.a0==SMCCC_RET_NOT_SUPPORTED?ENOTSUP:EINVAL;
	log_warn("Gunyah watchdog SMC %s %#x(%#x,%#x) returned a0=%#x (%s)",
		gunyah_wdt_call_name(func,arg1),func,arg1,arg2,
		(uint32_t)res.a0,strerror(result));
	return result;
}

static gunyah_watchdog_smc gunyah_smc=gunyah_wdt_smc_real;

gunyah_watchdog_smc gunyah_watchdog_set_smc(gunyah_watchdog_smc smc){
	gunyah_watchdog_smc previous=gunyah_smc;
	gunyah_smc=smc?:gunyah_wdt_smc_real;
	return previous;
}

static int gunyah_wdt_call(uint32_t func,uint32_t arg1,uint32_t arg2,uint64_t*elapsed_ms){
	return gunyah_smc(func,arg1,arg2,elapsed_ms);
}

static const char*gunyah_watchdog_state_name(gunyah_watchdog_effective_state state){
	switch(state){
		case GUNYAH_WATCHDOG_STATE_DISABLED:return "disabled";
		case GUNYAH_WATCHDOG_STATE_ENABLED:return "enabled";
		case GUNYAH_WATCHDOG_STATE_UNKNOWN:break;
	}
	return "unknown";
}

static void gunyah_watchdog_report(const char*operation,int result,
	gunyah_watchdog_effective_state state){
	if(result)log_warn("Gunyah watchdog %s failed: %s; effective state %s",
		operation,strerror(result),gunyah_watchdog_state_name(state));
	else log_debug("Gunyah watchdog %s succeeded; effective state %s",
		operation,gunyah_watchdog_state_name(state));
}

int gunyah_watchdog_start_service(watchdog_device*wd,gunyah_watchdog_invoke invoke,
	gunyah_watchdog_effective_state*state){
	gunyah_watchdog_effective_state local=GUNYAH_WATCHDOG_STATE_UNKNOWN;
	uint32_t ms;
	int r;
	if(!state)state=&local;
	*state=GUNYAH_WATCHDOG_STATE_UNKNOWN;
	if(!wd||!invoke||!wd->timeout||wd->timeout>GUNYAH_WDT_MAX_TIMEOUT)return EINVAL;
	ms=wd->timeout*1000U;
	r=invoke(GUNYAH_WDT_CONTROL,GUNYAH_WDT_CTRL_DISABLE,0);
	if(!r)*state=GUNYAH_WATCHDOG_STATE_DISABLED;
	gunyah_watchdog_report("disable",r,*state);
	if(r&&wd->running){
		return r;
	}
	r=invoke(GUNYAH_WDT_SET_TIME,ms,ms);
	gunyah_watchdog_report("set_time",r,*state);
	if(r)return r;
	r=invoke(GUNYAH_WDT_CONTROL,GUNYAH_WDT_CTRL_ENABLE,0);
	if(!r)*state=GUNYAH_WATCHDOG_STATE_ENABLED;
	gunyah_watchdog_report("enable",r,*state);
	return r;
}

static int gunyah_wdt_invoke(uint32_t func,uint32_t arg1,uint32_t arg2){
	return gunyah_wdt_call(func,arg1,arg2,NULL);
}

static uint64_t gunyah_wdt_status_ms;

/* As gunyah_wdt_invoke(), keeping the time since the last ping STATUS reports. */
static int gunyah_wdt_invoke_status(uint32_t func,uint32_t arg1,uint32_t arg2){
	uint64_t elapsed_ms=0;
	int r=gunyah_wdt_call(func,arg1,arg2,&elapsed_ms);
	if(!r&&func==GUNYAH_WDT_STATUS)gunyah_wdt_status_ms=elapsed_ms;
	return r;
}

/*
 * Whether this system takes the watchdog over. As Linux gunyah_wdt_probe(),
 * an unimplemented STATUS means there is no watchdog. With disabled
 * (gunyah_wdt.disable=1) it is left as the previous system left it: only
 * STATUS is called, nothing is written.
 */
int gunyah_watchdog_adopt(gunyah_watchdog_invoke invoke,bool disabled,bool*take_over){
	int r;
	if(unlikely(!invoke||!take_over))return EINVAL;
	*take_over=false;
	if((r=invoke(GUNYAH_WDT_STATUS,0,0))!=0){
		gunyah_wdt_state=GUNYAH_WATCHDOG_STATE_UNKNOWN;
		gunyah_watchdog_report("status",r,gunyah_wdt_state);
		return r==ENOTSUP?ENODEV:r;
	}
	gunyah_watchdog_report("status",0,gunyah_wdt_state);
	if(disabled){
		log_warn("gunyah-wdt: disabled on the command line, not taking over");
		return 0;
	}
	*take_over=true;
	return 0;
}

static int gunyah_wdt_start(watchdog_device*wd){
	return gunyah_watchdog_start_service(wd,gunyah_wdt_invoke,&gunyah_wdt_state);
}

static int gunyah_wdt_stop(watchdog_device*wd){
	int r;
	(void)wd;
	r=gunyah_wdt_call(GUNYAH_WDT_CONTROL,GUNYAH_WDT_CTRL_DISABLE,0,NULL);
	gunyah_wdt_state=r?GUNYAH_WATCHDOG_STATE_UNKNOWN:GUNYAH_WATCHDOG_STATE_DISABLED;
	gunyah_watchdog_report("disable",r,gunyah_wdt_state);
	return r;
}

static int gunyah_wdt_ping(watchdog_device*wd){
	int r;
	(void)wd;
	r=gunyah_wdt_call(GUNYAH_WDT_PING,0,0,NULL);
	if(r){
		gunyah_wdt_state=GUNYAH_WATCHDOG_STATE_UNKNOWN;
		gunyah_watchdog_report("ping",r,gunyah_wdt_state);
	}
	return r;
}

static int gunyah_wdt_set_timeout(watchdog_device*wd,uint32_t seconds){
	wd->timeout=seconds;
	return wd->running?gunyah_wdt_start(wd):0;
}

static int gunyah_wdt_get_timeleft(watchdog_device*wd,uint32_t*seconds){
	uint64_t elapsed_ms=0;
	uint32_t elapsed;
	int r;
	if((r=gunyah_wdt_call(GUNYAH_WDT_STATUS,0,0,&elapsed_ms))!=0){
		gunyah_wdt_state=GUNYAH_WATCHDOG_STATE_UNKNOWN;
		gunyah_watchdog_report("status",r,gunyah_wdt_state);
		return r;
	}
	gunyah_watchdog_report("status",0,gunyah_wdt_state);
	elapsed=(uint32_t)(elapsed_ms/1000U);
	*seconds=elapsed<wd->timeout?wd->timeout-elapsed:0;
	return 0;
}

static const watchdog_ops gunyah_wdt_ops={
	.start=gunyah_wdt_start,
	.stop=gunyah_wdt_stop,
	.ping=gunyah_wdt_ping,
	.set_timeout=gunyah_wdt_set_timeout,
	.get_timeleft=gunyah_wdt_get_timeleft,
};

int gunyah_watchdog_register(device*dev){
	bool take_over;
	int r;
	if(gunyah_wdt.registered){
		if(dev&&!gunyah_wdt.dev)gunyah_wdt.dev=dev;
		log_debug("Gunyah watchdog already registered");
		return 0;
	}
	if((r=gunyah_watchdog_adopt(gunyah_wdt_invoke_status,gunyah_wdt_disabled,&take_over))!=0)return r;
	log_debug("Gunyah watchdog found, %"FMT_U64" ms since the last ping; effective state %s",
		gunyah_wdt_status_ms,gunyah_watchdog_state_name(gunyah_wdt_state));
	if(!take_over)return 0;
	gunyah_wdt=(watchdog_device){
		.name="gunyah-wdt",
		.dev=dev,
		.ops=&gunyah_wdt_ops,
		.timeout=GUNYAH_WDT_TIMEOUT,
		.min_timeout=1,
		.max_timeout=GUNYAH_WDT_MAX_TIMEOUT,
	};
	return watchdog_register(&gunyah_wdt);
}

static const char*const gunyah_dt_compatibles[]={
	"qcom,gunyah-hypervisor",
	"qcom,haven-hypervisor",
	"gunyah-hypervisor",
	"qcom,scm",
};

bool gunyah_watchdog_dt_present(const void*tree){
	int psci;
	if(!tree||fdt_check_header(tree))return false;
	if((psci=fdt_path_offset(tree,"/psci"))<0)return false;
	if(fdt_stringlist_search(tree,psci,"method","smc")<0)return false;
	for(size_t i=0;i<ARRAY_SIZE(gunyah_dt_compatibles);i++)
		if(fdt_node_offset_by_compatible(tree,-1,gunyah_dt_compatibles[i])>=0)return true;
	return false;
}

int gunyah_watchdog_early_arm_with(const void*tree,gunyah_watchdog_smc smc){
	watchdog_device early={.timeout=GUNYAH_WDT_MAX_TIMEOUT};
	uint64_t elapsed_ms=0;
	int r;
	if(gunyah_early_armed)return 0;
	if(!gunyah_watchdog_dt_present(tree)){
		log_debug("Gunyah watchdog not selected by the device tree");
		return ENODEV;
	}
	if(smc)(void)gunyah_watchdog_set_smc(smc);
	if((r=gunyah_wdt_call(GUNYAH_WDT_STATUS,0,0,&elapsed_ms))!=0)return r==ENOTSUP?ENODEV:r;
	if((r=gunyah_watchdog_start_service(&early,gunyah_wdt_invoke,&gunyah_wdt_state))!=0){
		log_debug("Gunyah watchdog early arm failed: %d",r);
		return r;
	}
	gunyah_early_armed=true;
	log_debug("Gunyah watchdog armed early for %u s, %"FMT_U64" ms since the last ping",
		early.timeout,elapsed_ms);
	return 0;
}

int gunyah_watchdog_early_arm(const void*tree){
	return gunyah_watchdog_early_arm_with(tree,NULL);
}

bool gunyah_watchdog_early_armed(void){
	return gunyah_early_armed;
}

static int gunyah_early_handoff_prepare(device_handoff_participant*participant,void**prepared){
	(void)participant;
	*prepared=NULL;
	return 0;
}

static int gunyah_early_handoff_drain(device_handoff_participant*participant,void*prepared){
	(void)participant;
	(void)prepared;
	return 0;
}

static void gunyah_early_handoff_rollback(device_handoff_participant*participant,void*prepared){
	(void)participant;
	(void)prepared;
}

static void gunyah_early_handoff_release(device_handoff_participant*participant,void*prepared){
	(void)participant;
	(void)prepared;
}

static int gunyah_early_handoff_stop(device_handoff_participant*participant,void*prepared){
	int r;
	(void)participant;
	(void)prepared;
	if(!gunyah_early_armed)return 0;
	if((r=gunyah_wdt_call(GUNYAH_WDT_CONTROL,GUNYAH_WDT_CTRL_DISABLE,0,NULL))!=0)return r;
	gunyah_early_armed=false;
	return 0;
}

static const device_handoff_ops gunyah_early_handoff_ops={
	.prepare=gunyah_early_handoff_prepare,
	.drain=gunyah_early_handoff_drain,
	.rollback=gunyah_early_handoff_rollback,
	.release=gunyah_early_handoff_release,
	.stop=gunyah_early_handoff_stop,
};

static device_handoff_participant gunyah_early_handoff={
	.name="gunyah-wdt-early",
	.ops=&gunyah_early_handoff_ops,
	.phase=DEVICE_HANDOFF_PRODUCER,
};

device_handoff_participant*gunyah_watchdog_early_handoff(void){
	return &gunyah_early_handoff;
}

int gunyah_watchdog_early_handoff_register(void){
	if(gunyah_early_handoff.registered)return 0;
	return device_handoff_register(&gunyah_early_handoff);
}

int gunyah_watchdog_early_hand_over(void){
	int r;
	if(!gunyah_early_armed)return ENODEV;
	if((r=gunyah_watchdog_early_handoff_register())!=0)
		log_debug("Gunyah watchdog early handoff participant failed: %d",r);
	if((r=gunyah_watchdog_register(NULL))!=0){
		(void)gunyah_wdt_call(GUNYAH_WDT_CONTROL,GUNYAH_WDT_CTRL_DISABLE,0,NULL);
		gunyah_early_armed=false;
		log_debug("Gunyah watchdog hand-over failed: %d, disarmed",r);
		return r;
	}
	log_debug("Gunyah watchdog handed to the supervisor");
	return 0;
}

void gunyah_watchdog_early_reset(void){
	if(gunyah_early_handoff.registered)(void)device_handoff_unregister(&gunyah_early_handoff);
	gunyah_early_armed=false;
}

static void gunyah_watchdog_task_init(void){
	if(gunyah_early_armed)(void)gunyah_watchdog_early_hand_over();
}

REGISTER_TASK_INIT(gunyah_watchdog_task_init);
