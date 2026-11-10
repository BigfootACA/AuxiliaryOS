/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "sigsuspend-handoff-test"
#include"handoff-test-private.h"

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static bool sleeping(task*thread){
	selftest_wait wait=selftest_wait_begin("rt_sigsuspend task sleeps off CPU with a deadline",__FILE__,__LINE__);
	for(;;){
		sched_lock_acquire();
		bool asleep=thread->state==TASK_SLEEP&&!thread->oncpu&&thread->wake_at;
		unsigned state=thread->state;
		bool oncpu=thread->oncpu;
		uint64_t wake=thread->wake_at;
		sched_lock_release();
		if(asleep)return true;
		selftest_wait_check(&wait,true,"state=%u oncpu=%u wake_at=%llu",state,(unsigned)oncpu,(unsigned long long)wake);
		task_msleep(1);
	}
}

static int sigsuspend_handoff_selftest(void){
#if defined(HAVE_cpu_context_aarch64)
	handoff_user user={0};
	sched_handoff*token=NULL;
	passed=failed=0;
	if(!check(handoff_user_start_probe(&user,handoff_sigsuspend_probe_start,
		handoff_sigsuspend_probe_end-handoff_sigsuspend_probe_start),"start the EL0 signal waiter"))goto done;
	const uint32_t*counter=mm_pinned_data(user.memory)+PAGE_SIZE+sizeof(uint32_t);
	if(!check(handoff_wait_counter(counter,0)&&sleeping(user.thread),
		"the real rt_sigsuspend syscall blocks without a signal"))goto done;
	token=sched_handoff_prepare();
	if(!check(token!=NULL,"prepare a handoff while rt_sigsuspend sleeps"))goto done;
	int error=sched_handoff_begin(token,selftest_wait_budget());
	if(!error)error=sched_handoff_freeze(token,selftest_wait_budget());
	if(!check(!error,"freeze a task waiting in rt_sigsuspend"))goto done;
	sched_handoff_info info={0};
	check(!sched_handoff_query(token,&info)&&info.state==SCHED_HANDOFF_FROZEN&&
		info.participants==info.frozen&&user.thread->handoff_frozen,
		"the signal waiter acknowledges the machine freeze");
	check(!sched_handoff_cancel(token),"roll back the handoff without delivering a signal");
	check(sleeping(user.thread)&&handoff_user_count(&user)==1,
		"thaw preserves the pending rt_sigsuspend syscall");
done:
	if(token){
		(void)sched_handoff_cancel(token);
		check(!sched_handoff_destroy(token),"release the signal-wait handoff token");
	}
	if(user.started){
		int code=-1;
		check(!signal_send(user.thread,SIGKILL,SI_KERNEL,0),"wake the signal waiter after rollback");
		check(!task_join(user.thread,&code)&&code==128+SIGKILL,
			"the thawed task receives its real pending signal");
	}
	mm_pinned_unref(user.memory);
	log_info("sigsuspend handoff self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
#else
	(void)check;
	(void)sleeping;
	(void)passed;
	(void)failed;
	return ENOTSUP;
#endif
}

REGISTER_DRIVER_SELFTEST(sigsuspend_handoff,"sigsuspend-handoff","signal wait across machine handoff",sigsuspend_handoff_selftest,SELFTEST_ALLOW_ENOTSUP);
