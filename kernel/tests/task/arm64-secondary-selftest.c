/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "arm64-secondary-test"
#include<secondary.h>
#include<errno.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/soc/cpu.h>
#include<kernel/tests/selftest.h>

static arm64_secondary_data probe;
static arm64_secondary_args expected;
static unsigned flushed;
static bool complete;

static void observe_flush(void*address,size_t size){
	flushed++;
	complete=address==&probe&&size==sizeof(probe)&&
		memcmp(&probe.args,&expected,sizeof(expected))==0;
}

static int selftest(void){
	uintn_t line;
	asm volatile("mrs %0, ctr_el0":"=r"(line));
	line=4<<((line>>16)&15);
	bool isolated=line<=_Alignof(arm64_secondary_data)&&
		(uintn_t)&arm64_secondary_boot%line==0&&sizeof(arm64_secondary_boot)%line==0;
	memset(&probe,0xa5,sizeof(probe));
	for(size_t i=0;i<sizeof(expected)/sizeof(uint64_t);i++)
		((uint64_t*)&expected)[i]=0x12340000+i*PAGE_SIZE;
	flushed=0,complete=false;
	arm64_secondary_publish(&probe,&expected,observe_flush);
	bool published=flushed==1&&complete;
	unsigned online=0;
	for(size_t i=0;i<ARRAYLEN(cpus_virt_map);i++){
		cpu*c=cpus_virt_map[i];
		if(!c)continue;
		if(c->status!=CPU_RUNNING){
			log_error("FAIL: secondary CPU %"FMT_UN" did not start",c->index);
			return EIO;
		}
		online++;
	}
	if(!isolated)log_error("FAIL: secondary handoff shares a cache granule");
	if(!published)log_error("FAIL: final secondary arguments were not fully flushed");
	log_debug("secondary handoff isolated=%u published=%u online=%u",isolated,published,online);
	return isolated&&published&&online?0:EIO;
}

REGISTER_DRIVER_SELFTEST(arm64_secondary,"arm64-secondary",
	"secondary CPU cache handoff",selftest,0);
