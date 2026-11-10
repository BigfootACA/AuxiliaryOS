/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"handoff-test-private.h"

void handoff_park_test(void){
	handoff_worker worker={0};
	sched_handoff*token=NULL;
	if(!handoff_check(handoff_worker_start(&worker,true,-1),"start a peer for repeated park/rollback event races"))return;
	for(unsigned round=0;round<16;round++){
		token=sched_handoff_prepare();
		if(!handoff_check(token&&!sched_handoff_begin(token,selftest_wait_budget())&&!sched_handoff_freeze(token,selftest_wait_budget()),
			"repeated handoff parks CPUs and acknowledges every participant"))goto done;
		uint32_t previous=__atomic_load_n(&worker.counter,__ATOMIC_ACQUIRE);
		uint64_t inventory=mm_inventory_version();
		bool parked=true;
		for(unsigned event=0;event<64;event++){
			cpu_send();
			sched_handoff_info info={0};
			if(sched_handoff_query(token,&info)||info.state!=SCHED_HANDOFF_FROZEN||info.parked_cpus!=info.secondary_cpus)parked=false;
		}
		handoff_check(parked&&__atomic_load_n(&worker.counter,__ATOMIC_ACQUIRE)==previous,
			"unrelated events leave all CPUs parked and peers frozen");
		handoff_check(mm_inventory_version()==inventory,"parked event bursts and queries allocate no physical memory");
		if(!handoff_check(!sched_handoff_cancel(token)&&!sched_handoff_destroy(token),"cancel wakes parked CPUs before token destruction"))goto done;
		token=NULL;
		if(!handoff_check(handoff_wait_counter(&worker.counter,previous),"a peer resumes after each rollback and wake race"))goto done;
	}
done:
	if(token){
		(void)sched_handoff_cancel(token);
		(void)sched_handoff_destroy(token);
	}
	handoff_worker_stop(&worker);
}
