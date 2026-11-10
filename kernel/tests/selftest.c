/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Initdata-backed kernel self-test dispatcher. */

#define TAG "selftest"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<value.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/boot.h>
#include<kernel/tests/selftest.h>
#include<kernel/task/task-api.h>
#include<kernel/time/timer.h>
#include"../drivers/base/bus-private.h"

#define SELFTEST_SELECTOR_MAX CMDLINE_VALUE_MAX

static char driver_selectors[SELFTEST_SELECTOR_MAX];
static char memtest_argument[64];
static bool driver_selftest_requested;
static bool mm_selftest_requested;
static bool fs_selftest_requested;
static bool sched_selftest_requested;
static bool memtest_requested;
static bool kconf_selftest_requested;

bool selftest_requested(void){
	/* Deferred tests still follow the normal init handshake. */
	return driver_selftest_requested||mm_selftest_requested||fs_selftest_requested||
		sched_selftest_requested||memtest_requested;
}

static void driver_selftest_cmdline(cmdline_argument*argument){
	(void)argument;
	driver_selftest_requested=true;
}

REGISTER_CMDLINE(driver_selftest){
	.key="driver_selftest=",
	.type=cmd_cb_str,
	.callback.func=driver_selftest_cmdline,
	.target.ptr=driver_selectors,
	.val_len=sizeof(driver_selectors),
};

REGISTER_CMDLINE(mm_selftest){
	.key="mm_selftest",
	.type=cmd_cb_bool,
	.target.boolean=&mm_selftest_requested,
	.val_len=sizeof(mm_selftest_requested),
};

REGISTER_CMDLINE(fs_selftest){
	.key="fs_selftest",
	.type=cmd_cb_bool,
	.target.boolean=&fs_selftest_requested,
	.val_len=sizeof(fs_selftest_requested),
};

REGISTER_CMDLINE(sched_selftest){
	.key="sched_selftest",
	.type=cmd_cb_bool,
	.target.boolean=&sched_selftest_requested,
	.val_len=sizeof(sched_selftest_requested),
};

REGISTER_CMDLINE(kconf_selftest){
	.key="kconf_selftest",
	.type=cmd_cb_bool,
	.target.boolean=&kconf_selftest_requested,
	.val_len=sizeof(kconf_selftest_requested),
};

static void memtest_cmdline(cmdline_argument*argument){
	(void)argument;
	memtest_requested=true;
}

REGISTER_CMDLINE(memtest){
	.key="memtest=",
	.type=cmd_cb_str,
	.callback.func=memtest_cmdline,
	.target.ptr=memtest_argument,
	.val_len=sizeof(memtest_argument),
};

static bool selftest_token_equal(
	const char*token,size_t length,const char*selector
){
	return selector&&strlen(selector)==length&&
		strncmp(token,selector,length)==0;
}

static bool selftest_selector_has(const char*value,const char*selector){
	const char*token=value,*end;
	if(unlikely(!value||!selector||!*selector))return false;
	while(*token){
		while(*token==',')token++;
		if(!*token)break;
		end=strchr(token,',');
		if(!end)end=token+strlen(token);
		if(selftest_token_equal(token,(size_t)(end-token),selector))return true;
		token=end;
	}
	return false;
}

static bool selftest_command_requested(const char*command){
	if(!strcmp(command,"mm_selftest"))return mm_selftest_requested;
	if(!strcmp(command,"fs_selftest"))return fs_selftest_requested;
	if(!strcmp(command,"sched_selftest"))return sched_selftest_requested;
	if(!strcmp(command,"memtest"))return memtest_requested;
	if(!strcmp(command,"kconf_selftest"))return kconf_selftest_requested;
	return false;
}

const char*selftest_get_argument(const char*command){
	if(!command)return NULL;
	if(!strcmp(command,"memtest")&&memtest_requested)return memtest_argument;
	return NULL;
}

static bool selftest_is_registered_driver(const char*token,size_t length){
	FOREACH_INITDATA(INITDATA_SELFTEST,item){
		const selftest_entry*entry=item.data->value;
		if(entry&&(entry->flags&SELFTEST_DRIVER)&&selftest_token_equal(token,length,entry->selector))return true;
	}
	return false;
}

static void selftest_warn_unknown(const char*value){
	const char*token=value,*end;
	while(token&&*token){
		while(*token==',')token++;
		if(!*token)break;
		end=strchr(token,',');
		if(!end)end=token+strlen(token);
		if(!selftest_is_registered_driver(token,(size_t)(end-token)))
			log_warn("unknown driver self test: %.*s",(int)(end-token),token);
		token=end;
	}
}

static int selftest_run_one(const selftest_entry*entry){
	int r;
	uint64_t start;
	if(unlikely(!entry||!entry->run||!entry->description))return EINVAL;
	log_info("starting %s",entry->selector);
	start=timer_read_milliseconds();
	if(!(entry->flags&SELFTEST_NO_BUS_FLUSH))device_bus_flush();
	r=entry->run();
	log_info("finished %s in %llu ms",entry->selector,
		(unsigned long long)(timer_read_milliseconds()-start));
	if(!r){
		log_info("%s passed",entry->description);
		return 0;
	}
	if((r==ENODEV&&(entry->flags&SELFTEST_ALLOW_ENODEV))||(r==ENOTSUP&&(entry->flags&SELFTEST_ALLOW_ENOTSUP))){
		log_info("%s skipped: %s",entry->description,strerror(r));
		return 0;
	}
	log_error("FAIL: %s: %s",entry->description,strerror(r));
	return r;
}

static bool selftest_all_drivers_selected(void){
	if(!driver_selftest_requested)return false;
	if(!driver_selectors[0])return true;
	return !strcmp(driver_selectors,"all")||!strcmp(driver_selectors,"yes")||
		!strcmp(driver_selectors,"1")||!strcmp(driver_selectors,"true");
}

static bool selftest_driver_selected(const selftest_entry*entry,const char*selectors,bool all){
	return (all&&!(entry->flags&SELFTEST_EXPLICIT))||
		selftest_selector_has(selectors,entry->selector);
}

static bool selftest_entry_selected(const selftest_entry*entry,
	bool all_drivers,bool have_drivers
){
	if(entry->flags&SELFTEST_DRIVER)
		return have_drivers&&selftest_driver_selected(entry,driver_selectors,all_drivers);
	return selftest_command_requested(entry->command);
}

static int selftest_deferred_task(void*arg){
	bool all_drivers=selftest_all_drivers_selected();
	bool have_drivers=all_drivers||(driver_selftest_requested&&driver_selectors[0]!=0);
	(void)arg;
	while(!kernel_boot_completed())task_msleep(10);
	FOREACH_INITDATA(INITDATA_SELFTEST,item){
		const selftest_entry*entry=item.data->value;
		if(!entry||!(entry->flags&SELFTEST_DEFER))continue;
		if(selftest_entry_selected(entry,all_drivers,have_drivers))
			(void)selftest_run_one(entry);
	}
	return 0;
}

static int selftest_selection_test(void){
	selftest_entry entry={.selector="fault-probe",.flags=SELFTEST_DRIVER|SELFTEST_EXPLICIT};
	if(selftest_driver_selected(&entry,"all",true)||
		selftest_driver_selected(&entry,"",true)||
		selftest_driver_selected(&entry,"other-fault-probe",false)||
		selftest_driver_selected(&entry,"fault-probe-other",false)||
		!selftest_driver_selected(&entry,"fault-probe",false)||
		!selftest_driver_selected(&entry,"other,fault-probe,last",false))return EIO;
	entry.flags=SELFTEST_DRIVER;
	if(!selftest_driver_selected(&entry,"all",true))return EIO;
	log_info("selftest selection: 7 checks, 0 failures");
	return 0;
}
REGISTER_DRIVER_SELFTEST(selftest_selection,"selftest-selection","Explicit selftest selection",
	selftest_selection_test,SELFTEST_DEFAULT);

static void selftest_run_requested(void){
	bool all_drivers=selftest_all_drivers_selected();
	bool have_drivers=all_drivers||(driver_selftest_requested&&driver_selectors[0]!=0);
	bool deferred=false;

#ifndef CONFIG_FULL_SELFTEST
	if(have_drivers)log_info("unavailable driver integration selftests skipped: disabled in configuration");
	if(fs_selftest_requested)log_info("filesystem selftests skipped: disabled in configuration");
#endif
#ifndef CONFIG_MM_SELFTEST
	if(mm_selftest_requested||memtest_requested)log_info("memory selftests skipped: disabled in configuration");
#endif
#ifndef CONFIG_SCHED_SELFTEST
	if(sched_selftest_requested)log_info("scheduler selftests skipped: disabled in configuration");
#endif
#ifndef CONFIG_FULL_SELFTEST
	if(kconf_selftest_requested)log_info("kconf selftests skipped: disabled in configuration");
#endif
	if(have_drivers&&!all_drivers)selftest_warn_unknown(driver_selectors);

	FOREACH_INITDATA(INITDATA_SELFTEST,item){
		const selftest_entry*entry=item.data->value;
		if(unlikely(!entry||!entry->selector||!entry->command))continue;
		if(!selftest_entry_selected(entry,all_drivers,have_drivers))continue;
		if(entry->flags&SELFTEST_DEFER)deferred=true;
		else (void)selftest_run_one(entry);
	}
	if(deferred){
		task*worker=task_create_kernel_ex("selftest-deferred",selftest_deferred_task,
			NULL,TASK_PRIORITY_DEFAULT,true);
		if(!worker||task_start(worker))
			log_error("cannot start deferred selftests");
	}
}

REGISTER_PROBE_INIT(selftest_run_requested);
