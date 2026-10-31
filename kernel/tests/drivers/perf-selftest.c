/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<kernel/perf/perf.h>
#include<kernel/tests/selftest.h>

typedef struct perf_test_state{
	bool used;
	uint64_t value;
	bool started_after_add;
	bool started_disabled;
}perf_test_state;

static int perf_test_event_init(perf_event*event){
	return event->attr.type==PERF_TYPE_RAW?0:EOPNOTSUPP;
}

static int perf_test_add(perf_event*event,unsigned flags){
	perf_test_state*state=event->pmu->private;
	(void)flags;
	if(state->used)return EBUSY;
	state->used=true;
	event->index=0;
	return 0;
}

static void perf_test_del(perf_event*event,unsigned flags){
	perf_test_state*state=event->pmu->private;
	(void)flags;
	state->used=false;
}

static uint64_t perf_test_read(perf_event*event){
	perf_test_state*state=event->pmu->private;
	return ++state->value;
}

static void perf_test_reset(perf_event*event){
	perf_test_state*state=event->pmu->private;
	state->value=0;
}

static void perf_test_start(perf_event*event,unsigned flags){
	perf_test_state*state=event->pmu->private;
	(void)flags;
	state->started_after_add=event->added;
	state->started_disabled=!!(event->attr.flags&PERF_ATTR_DISABLED);
}

static const perf_pmu_ops perf_test_ops={
	.event_init=perf_test_event_init,
	.add=perf_test_add,
	.del=perf_test_del,
	.read=perf_test_read,
	.reset=perf_test_reset,
	.start=perf_test_start,
};

static int perf_selftest(void){
	struct perf_event_attr attr={
		.type=PERF_TYPE_RAW,
		.size=sizeof(attr),
		.config=0x11,
		.flags=PERF_ATTR_DISABLED,
	};
	perf_test_state state={0};
	perf_pmu pmu={
		.name="perf-selftest",
		.counter_count=1,
		.ops=&perf_test_ops,
		.private=&state,
	};
	perf_event event,other,short_event,activated;
	struct perf_event_attr short_attr=attr,bad_attr=attr;
	uint64_t before,after;
	int r;
	if((r=perf_pmu_register(&pmu))!=0)return r;
	short_attr.size=PERF_ATTR_SIZE_VER0;
	if((r=perf_event_init(&short_event,&short_attr,&pmu))!=0)goto unregister;
	bad_attr.size=PERF_ATTR_SIZE_VER0-1;
	if(perf_event_init(&short_event,&bad_attr,&pmu)!=EINVAL){
		r=EIO;
		goto unregister;
	}
	if((r=perf_event_init(&event,&attr,&pmu))!=0)goto unregister;
	if((r=perf_event_init(&other,&attr,&pmu))!=0)goto unregister;
	if((r=perf_event_add(&event,0))!=0)goto unregister;
	if(perf_event_add(&other,0)!=EBUSY){
		r=EIO;
		goto delete;
	}
	if((r=perf_event_start(&event,0))!=0)goto delete;
	before=perf_event_read(&event);
	after=perf_event_read(&event);
	if(after<=before){
		r=EIO;
		goto delete;
	}
	if((r=perf_event_reset(&event))!=0)goto delete;
	if(perf_event_read(&event)!=1){
		r=EIO;
		goto delete;
	}
	perf_event_del(&event,0);
	if((r=perf_event_init(&activated,&attr,&pmu))!=0)goto unregister;
	state.started_after_add=state.started_disabled=true;
	if((r=perf_event_activate(&activated,0))!=0)goto unregister;
	if(
		!state.started_after_add||state.started_disabled||
		!activated.added||!activated.enabled||
		(activated.attr.flags&PERF_ATTR_DISABLED)
	){
		r=EIO;
		perf_event_del(&activated,0);
		goto unregister;
	}
	perf_event_del(&activated,0);
	r=0;
	goto unregister;
delete:
	perf_event_del(&event,0);
unregister:
	perf_pmu_unregister(&pmu);
	return r;
}

REGISTER_DRIVER_SELFTEST(perf,"perf","perf self test",perf_selftest,SELFTEST_ALLOW_ENODEV);
