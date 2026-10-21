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
	for(unsigned i=0;i<200;i++){
		if(__atomic_load_n(&wd->running,__ATOMIC_ACQUIRE))return true;
		task_msleep(10);
	}
	return false;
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
	#undef check
	if(failed)log_error("watchdog self-test: %d failures",failed);
	else log_info("watchdog self-test: all checks passed");
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(watchdog,"watchdog","watchdog core and handoff self test",watchdog_selftest,SELFTEST_DEFAULT);
