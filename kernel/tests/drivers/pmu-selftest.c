/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include <defines.h>
#include <errno.h>
#include <stdint.h>
#include <kernel/perf/perf.h>
#include <kernel/perf/pmu.h>
#include <kernel/tests/selftest.h>

static int pmu_selftest(void){
	struct perf_event_attr attr={
		.type=PERF_TYPE_HARDWARE,
		.size=sizeof(attr),
		.config=PERF_COUNT_HW_CPU_CYCLES,
		.flags=PERF_ATTR_DISABLED,
	};
	perf_pmu*pmu;
	perf_event event;
	uint64_t before,after;
	unsigned i;
	int r;
	if(!pmu_available())RET(ENODEV);
	if(!(pmu=perf_pmu_default()))RET(ENODEV);
	if((r=perf_event_init(&event,&attr,pmu))!=0)return r;
	if((r=perf_event_add(&event,0))!=0)return r;
	if((r=perf_event_start(&event,0))!=0)goto delete;
	before=perf_event_read(&event);
	for(i=0;i<1000;i++)__asm__ volatile("nop");
	after=perf_event_read(&event);
	r=after>before?0:EIO;
	perf_event_stop(&event,0);
delete:
	perf_event_del(&event,0);
	return r;
}

REGISTER_DRIVER_SELFTEST(pmu,"pmu","PMU self test",pmu_selftest,SELFTEST_ALLOW_ENODEV|SELFTEST_ALLOW_ENOTSUP);
