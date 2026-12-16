/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "watchdog-test"
#include<defines.h>
#include<kernel/tests/selftest.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<kernel/core/log.h>
#include<kernel/soc/watchdog.h>
#include<kernel/task/task-api.h>
#include<kernel/core/irq.h>
#ifdef CONFIG_WATCHDOG_QCOM
#include"../../drivers/watchdog/gunyah-wdt-internal.h"

static struct{
	unsigned count;
	int error[3];
	uint32_t call[3],arg1[3],arg2[3];
}gunyah_mock;

static int gunyah_mock_call(uint32_t func,uint32_t arg1,uint32_t arg2){
	unsigned index=gunyah_mock.count++;
	if(index>=3)return EOVERFLOW;
	gunyah_mock.call[index]=func;
	gunyah_mock.arg1[index]=arg1;
	gunyah_mock.arg2[index]=arg2;
	return gunyah_mock.error[index];
}
#endif

typedef struct pretimeout_test{
	unsigned calls;
	bool masked,fail,hold;
	completion entered,release;
	int released;
	int nested,unregister;
	watchdog_pretimeout*entry;
}pretimeout_test;

static int test_pretimeout(void*arg){
	pretimeout_test*test=arg;
	test->masked=!irq_enabled();
	if(!test->calls)test->nested=watchdog_pretimeout_notify();
	test->unregister=watchdog_pretimeout_unregister(test->entry);
	if(test->hold&&!test->calls){
		complete(&test->entered);
		test->released=selftest_wait_completion(&test->release);
	}
	__atomic_add_fetch(&test->calls,1,__ATOMIC_RELEASE);
	return test->fail?EIO:0;
}

static int unregister_pretimeout(watchdog_pretimeout*entry){
	int r=EBUSY;
	selftest_wait_loop_state("watchdog pretimeout unregister leaves EBUSY","result=%d",r){
		r=watchdog_pretimeout_unregister(entry);
		if(r!=EBUSY)return r;
		task_msleep(10);
	}
}

typedef struct mock_watchdog{
	unsigned starts;
	unsigned stops;
	unsigned pings;
}mock_watchdog;

static mock_watchdog mock;

static int mock_start(watchdog_device*wd){
	(void)wd;
	__atomic_fetch_add(&mock.starts,1,__ATOMIC_RELAXED);
	return 0;
}

static int mock_stop(watchdog_device*wd){
	(void)wd;
	__atomic_fetch_add(&mock.stops,1,__ATOMIC_RELAXED);
	return 0;
}

static int mock_ping(watchdog_device*wd){
	(void)wd;
	__atomic_fetch_add(&mock.pings,1,__ATOMIC_RELAXED);
	return 0;
}

static const watchdog_ops mock_ops={
	.start=mock_start,
	.stop=mock_stop,
	.ping=mock_ping,
};

/* The supervisor starts the watchdog on its own; give it a moment. */
static bool wait_running(watchdog_device*wd){
	selftest_wait_loop("watchdog supervisor starts the watchdog device"){
		if(__atomic_load_n(&wd->running,__ATOMIC_ACQUIRE))return true;
		task_msleep(10);
	}
}

static int watchdog_selftest(void){
	static watchdog_device wd;
	int failed=0;
	#define check(c) do{ \
		if(!(c)){ \
			log_error("FAIL %s:%d: %s",__FILE__,__LINE__,#c); \
			failed++; \
		} \
	}while(0)
	#ifdef CONFIG_WATCHDOG_QCOM
	watchdog_device service={.timeout=15};
	gunyah_watchdog_effective_state state;
	gunyah_mock=(typeof(gunyah_mock)){.error={EINVAL,0,0}};
	check(!gunyah_watchdog_start_service(&service,gunyah_mock_call,&state)&&
		state==GUNYAH_WATCHDOG_STATE_ENABLED&&gunyah_mock.count==3);
	check(gunyah_mock.call[0]==0x86000005&&gunyah_mock.arg1[0]==2&&
		gunyah_mock.call[1]==0x86000008&&gunyah_mock.arg1[1]==15000&&gunyah_mock.arg2[1]==15000&&
		gunyah_mock.call[2]==0x86000005&&gunyah_mock.arg1[2]==3);
	service.running=true;
	gunyah_mock=(typeof(gunyah_mock)){.error={EINVAL,0,0}};
	check(gunyah_watchdog_start_service(&service,gunyah_mock_call,&state)==EINVAL&&
		state==GUNYAH_WATCHDOG_STATE_UNKNOWN&&gunyah_mock.count==1);
	service.running=false;
	gunyah_mock=(typeof(gunyah_mock)){.error={0,EIO,0}};
	check(gunyah_watchdog_start_service(&service,gunyah_mock_call,&state)==EIO&&
		state==GUNYAH_WATCHDOG_STATE_DISABLED&&gunyah_mock.count==2);
	gunyah_mock=(typeof(gunyah_mock)){.error={0,0,EPERM}};
	check(gunyah_watchdog_start_service(&service,gunyah_mock_call,&state)==EPERM&&
		state==GUNYAH_WATCHDOG_STATE_DISABLED&&gunyah_mock.count==3);
	gunyah_mock=(typeof(gunyah_mock)){.error={EINVAL,EIO,0}};
	check(gunyah_watchdog_start_service(&service,gunyah_mock_call,&state)==EIO&&
		state==GUNYAH_WATCHDOG_STATE_UNKNOWN&&gunyah_mock.count==2);
	gunyah_mock=(typeof(gunyah_mock)){.error={EINVAL,0,EPERM}};
	check(gunyah_watchdog_start_service(&service,gunyah_mock_call,&state)==EPERM&&
		state==GUNYAH_WATCHDOG_STATE_UNKNOWN&&gunyah_mock.count==3);
	/* Registration: gunyah_wdt.disable=1 reads STATUS and writes nothing. */
	bool take_over=true;
	gunyah_mock=(typeof(gunyah_mock)){0};
	check(!gunyah_watchdog_adopt(gunyah_mock_call,true,&take_over)&&!take_over&&
		gunyah_mock.count==1&&gunyah_mock.call[0]==0x86000006);
	gunyah_mock=(typeof(gunyah_mock)){0};
	check(!gunyah_watchdog_adopt(gunyah_mock_call,false,&take_over)&&take_over&&
		gunyah_mock.count==1&&gunyah_mock.call[0]==0x86000006);
	gunyah_mock=(typeof(gunyah_mock)){.error={ENOTSUP}};
	check(gunyah_watchdog_adopt(gunyah_mock_call,false,&take_over)==ENODEV&&!take_over&&
		gunyah_mock.count==1);
	gunyah_mock=(typeof(gunyah_mock)){.error={EIO}};
	check(gunyah_watchdog_adopt(gunyah_mock_call,true,&take_over)==EIO&&!take_over&&
		gunyah_mock.count==1);
	#endif
	static const struct{
		kern_reboot_mode mode;
		bool expired,panic,keep;
	}policies[]={
		{REBOOT_REBOOT_WARM,false,false,false},
		{REBOOT_REBOOT_COLD,false,false,false},
		{REBOOT_REBOOT_WARM,true,false,true},
		{REBOOT_REBOOT_COLD,false,true,true},
		{REBOOT_POWER_OFF,false,false,false},
		{REBOOT_POWER_OFF,true,false,false},
		{REBOOT_POWER_OFF,true,true,false},
		{REBOOT_HALT,true,true,false},
	};
	for(unsigned i=0;i<ARRAY_SIZE(policies);i++){
		unsigned flags=kern_reboot_watchdog_flags(policies[i].mode,policies[i].expired,policies[i].panic);
		bool restart=policies[i].mode==REBOOT_REBOOT_WARM||policies[i].mode==REBOOT_REBOOT_COLD;
		check(!!(flags&REBOOT_NOTIFY_WATCHDOG_BACKSTOP)==policies[i].keep);
		check(watchdog_reboot_action(policies[i].mode,false,flags)==
			(policies[i].keep?WDOG_REBOOT_KEEP:WDOG_REBOOT_STOP));
		check(watchdog_reboot_action(policies[i].mode,true,flags)==
			(restart?WDOG_REBOOT_RESTART:WDOG_REBOOT_STOP));
	}
	check(REBOOT_PRIO_FIRMWARE_FALLBACK==REBOOT_PRIO_FIRMWARE+1U);
	check(REBOOT_PRIO_ACTION-1U<REBOOT_PRIO_FIRMWARE&&REBOOT_PRIO_FIRMWARE_FALLBACK<REBOOT_PRIO_POST);
	wd=(watchdog_device){.name="selftest-wdt",.ops=&mock_ops,.timeout=30,.max_timeout=60};
	check(watchdog_register(&wd)==0);
	check(wd.handoff_registered);
	check(wait_running(&wd));
	/* What ExitBootServices does to every watchdog before the next OS runs. */
	check(wd.handoff.ops&&wd.handoff.ops->stop(&wd.handoff,&wd)==0);
	check(!wd.running&&__atomic_load_n(&mock.stops,__ATOMIC_RELAXED)==1);
	check(wd.handoff.ops->stop(&wd.handoff,&wd)==0&&__atomic_load_n(&mock.stops,__ATOMIC_RELAXED)==1);
	check(watchdog_unregister(&wd)==0);
	check(!wd.handoff_registered&&!wd.registered);
	check(watchdog_get("selftest-wdt")==NULL);
	static pretimeout_test test[2];
	static watchdog_pretimeout entry[2];
	for(unsigned i=0;i<2;i++){
		test[i]=(pretimeout_test){.entry=&entry[i],.fail=i==1};
		entry[i]=(watchdog_pretimeout){.dump=test_pretimeout,.data=&test[i]};
		check(!watchdog_pretimeout_register(&entry[i]));
	}
	check(watchdog_pretimeout_register(&entry[0])==EEXIST);
	uintn_t flags=irq_save();
	int notified=watchdog_pretimeout_notify();
	irq_restore(flags);
	check(!notified);
	selftest_wait_while(__atomic_load_n(&test[0].calls,__ATOMIC_ACQUIRE)<2||
		__atomic_load_n(&test[1].calls,__ATOMIC_ACQUIRE)<2)task_msleep(10);
	for(unsigned i=0;i<2;i++){
		check(__atomic_load_n(&test[i].calls,__ATOMIC_ACQUIRE)==2&&!test[i].masked&&
			!test[i].nested&&test[i].unregister==EBUSY);
		check(!unregister_pretimeout(&entry[i]));
	}
	check(watchdog_pretimeout_unregister(&entry[0])==ENOENT);
	test[0]=(pretimeout_test){.entry=&entry[0],.hold=true};
	completion_init(&test[0].entered,"watchdog-diagnostic-enter");
	completion_init(&test[0].release,"watchdog-diagnostic-release");
	check(!watchdog_pretimeout_register(&entry[0]));
	check(!watchdog_pretimeout_notify());
	check(!selftest_wait_completion(&test[0].entered));
	check(watchdog_pretimeout_unregister(&entry[0])==EBUSY);
	complete(&test[0].release);
	selftest_wait_while(__atomic_load_n(&test[0].calls,__ATOMIC_ACQUIRE)<2)task_msleep(10);
	check(!unregister_pretimeout(&entry[0]));
	check(!test[0].released&&__atomic_load_n(&test[0].calls,__ATOMIC_ACQUIRE)==2);
	check(!watchdog_pretimeout_notify());
	task_msleep(20);
	check(__atomic_load_n(&test[0].calls,__ATOMIC_ACQUIRE)==2);
	#undef check
	if(failed)log_error("watchdog self-test: %d failures",failed);
	else log_info("watchdog self-test: all checks passed");
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(watchdog,"watchdog","watchdog core and handoff self test",watchdog_selftest,SELFTEST_DEFAULT);
