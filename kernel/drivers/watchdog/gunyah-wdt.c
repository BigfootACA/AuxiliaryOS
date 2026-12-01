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
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/soc/watchdog.h>
#include<smccc.h>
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

static int gunyah_wdt_call(uint32_t func,uint32_t arg1,uint32_t arg2,arm_smccc_res*res){
	arm_smccc_res local;
	if(!res)res=&local;
	arm_smccc_smc(func,arg1,arg2,0,0,0,0,0,res);
	if(!res->a0)return 0;
	return (int32_t)res->a0==SMCCC_RET_NOT_SUPPORTED?ENOTSUP:EINVAL;
}

int gunyah_watchdog_start_service(watchdog_device*wd,gunyah_watchdog_invoke invoke){
	uint32_t ms;
	int r;
	if(!wd||!invoke||!wd->timeout||wd->timeout>GUNYAH_WDT_MAX_TIMEOUT)return EINVAL;
	ms=wd->timeout*1000U;
	r=invoke(GUNYAH_WDT_CONTROL,GUNYAH_WDT_CTRL_DISABLE,0);
	if(r&&wd->running)return r;
	if((r=invoke(GUNYAH_WDT_SET_TIME,ms,ms))!=0)return r;
	return invoke(GUNYAH_WDT_CONTROL,GUNYAH_WDT_CTRL_ENABLE,0);
}

static int gunyah_wdt_invoke(uint32_t func,uint32_t arg1,uint32_t arg2){
	return gunyah_wdt_call(func,arg1,arg2,NULL);
}

static int gunyah_wdt_start(watchdog_device*wd){
	return gunyah_watchdog_start_service(wd,gunyah_wdt_invoke);
}

static int gunyah_wdt_stop(watchdog_device*wd){
	(void)wd;
	return gunyah_wdt_call(GUNYAH_WDT_CONTROL,GUNYAH_WDT_CTRL_DISABLE,0,NULL);
}

static int gunyah_wdt_ping(watchdog_device*wd){
	(void)wd;
	return gunyah_wdt_call(GUNYAH_WDT_PING,0,0,NULL);
}

static int gunyah_wdt_set_timeout(watchdog_device*wd,uint32_t seconds){
	wd->timeout=seconds;
	return wd->running?gunyah_wdt_start(wd):0;
}

static int gunyah_wdt_get_timeleft(watchdog_device*wd,uint32_t*seconds){
	arm_smccc_res res;
	uint32_t elapsed;
	int r;
	if((r=gunyah_wdt_call(GUNYAH_WDT_STATUS,0,0,&res))!=0)return r;
	elapsed=(uint32_t)(res.a2/1000U);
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
	arm_smccc_res res;
	int r;
	if(gunyah_wdt.registered)return 0;
	/* As Linux gunyah_wdt_probe(): an unimplemented STATUS means no watchdog. */
	if((r=gunyah_wdt_call(GUNYAH_WDT_STATUS,0,0,&res))!=0)return r==ENOTSUP?ENODEV:r;
	log_debug("Gunyah watchdog found, %"FMT_U64" ms since the last ping",(uint64_t)res.a2);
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
