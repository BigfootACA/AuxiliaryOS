/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "usb-test"
#include<defines.h>
#include<errno.h>
#include<kernel/tests/selftest.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/usb/usb.h>
#include"usb-selftest-private.h"

typedef struct urb_lifecycle_test{
	usb_test_state*state;
	usb_device*udev;
	usb_urb*urb;
	uint8_t buffer[8];
	completion callback_entered;
	completion callback_release;
	completion kill_started;
	completion kill_done;
	completion poison_started;
	completion poison_done;
	completion submit_done;
	task*submitter;
	task*killer;
	unsigned callbacks;
	int submit_result;
	int resubmit_result;
	bool hold_callback;
	bool kill_blocked;
	bool killer_ref_acquired;
	bool poisoner_ref_acquired;
	bool callback_freed;
}urb_lifecycle_test;

static int urb_submit_worker(void*arg){
	urb_lifecycle_test*test=arg;
	test->submit_result=usb_submit_urb(test->urb);
	complete(&test->submit_done);
	return 0;
}

static int urb_kill_worker(void*arg){
	urb_lifecycle_test*test=arg;
	test->killer_ref_acquired=usb_get_urb(test->urb)!=NULL;
	complete(&test->kill_started);
	if(test->killer_ref_acquired){
		usb_kill_urb(test->urb);
		usb_free_urb(test->urb);
	}
	complete(&test->kill_done);
	return 0;
}

static int urb_kill_after_submit_worker(void*arg){
	urb_lifecycle_test*test=arg;
	test->killer_ref_acquired=usb_get_urb(test->urb)!=NULL;
	complete(&test->kill_started);
	while(wait_for_completion(&test->submit_done)==EINTR){}
	if(test->killer_ref_acquired){
		usb_kill_urb(test->urb);
		usb_free_urb(test->urb);
	}
	complete(&test->kill_done);
	return 0;
}

static int urb_poison_worker(void*arg){
	urb_lifecycle_test*test=arg;
	test->poisoner_ref_acquired=usb_get_urb(test->urb)!=NULL;
	complete(&test->poison_started);
	if(test->poisoner_ref_acquired){
		usb_poison_urb(test->urb);
		usb_free_urb(test->urb);
	}
	complete(&test->poison_done);
	return 0;
}

static void urb_lifecycle_callback(usb_urb*urb){
	urb_lifecycle_test*test=urb->context;
	test->callbacks++;
	if(test->callbacks!=1)return;
	if(test->hold_callback){
		complete(&test->callback_entered);
		while(wait_for_completion(&test->callback_release)==EINTR){}
	}
	usb_fill_bulk_urb(
		urb,test->udev,0x81,test->buffer,sizeof(test->buffer),urb_lifecycle_callback,test
	);
	test->resubmit_result=usb_submit_urb(urb);
}

static void urb_free_callback(usb_urb*urb){
	urb_lifecycle_test*test=urb->context;
	test->callbacks++;
	usb_free_urb(urb);
	test->callback_freed=true;
}

static bool wait_for_urb_reject(usb_urb*urb){
	for(unsigned i=0;i<100;i++){
		bool rejected;
		spinlock_lock(&urb->state_lock);
		rejected=urb->reject;
		spinlock_unlock(&urb->state_lock);
		if(rejected)return true;
		task_msleep(1);
	}
	return false;
}

static void test_urb_kill_waits(usb_test_state*state,usb_device*udev){
	urb_lifecycle_test test={
		.state=state,
		.udev=udev,
		.callback_entered=completion_initiator("usb-urb-callback-entered"),
		.callback_release=completion_initiator("usb-urb-callback-release"),
		.kill_started=completion_initiator("usb-urb-kill-started"),
		.kill_done=completion_initiator("usb-urb-kill-done"),
		.submit_done=completion_initiator("usb-urb-submit-done"),
		.hold_callback=true,
	};
	bool submitted=false,submitter_started=false,killer_started=false,killer_task_started=false;
	int code;
	test.urb=usb_alloc_urb();
	if(!test.urb){
		check(false,"allocate a URB for the kill/callback lifetime race");
		return;
	}
	usb_fill_bulk_urb(
		test.urb,udev,0x81,test.buffer,sizeof(test.buffer),urb_lifecycle_callback,&test
	);
	completion_init(&state->submit_entered,"usb-urb-submit-entered");
	completion_init(&state->submit_release,"usb-urb-submit-release");
	state->hold_submit=true;
	test.submitter=task_create_kernel_ex("usb-urb-submit",urb_submit_worker,&test,TASK_PRIORITY_DEFAULT,false);
	if(test.submitter){
		if(!task_start(test.submitter)){
			submitter_started=true;
			if(!selftest_wait_completion(&state->submit_entered)){
				submitted=true;
				state->hold_submit=false;
				complete(&state->submit_release);
			}
		}else{
			task_free(test.submitter),test.submitter=NULL;
		}
	}
	if(submitted&&!selftest_wait_completion(&test.callback_entered)){
		test.killer=task_create_kernel_ex("usb-urb-kill",urb_kill_worker,&test,TASK_PRIORITY_DEFAULT,false);
		if(test.killer){
			if(!task_start(test.killer)){
				killer_task_started=true;
				killer_started=!selftest_wait_completion(&test.kill_started);
			}else task_free(test.killer),test.killer=NULL;
		}
	}
	if(killer_started){
		test.kill_blocked=wait_for_completion_timeout(&test.kill_done,20)==ETIMEDOUT;
		check(test.kill_blocked,"usb_kill_urb waits for a completion callback");
		check(test.killer_ref_acquired,"the concurrent killer holds a URB owner reference");
		check(wait_for_urb_reject(test.urb),"usb_kill_urb rejects callback resubmission before waiting");
	}
	complete(&test.callback_release);
	complete(&state->submit_release);
	if(test.submitter&&submitter_started){
		code=task_join(test.submitter,NULL);
		check(!code,"join the URB submitter after callback release");
	}
	if(test.killer&&killer_task_started){
		code=task_join(test.killer,NULL);
		check(!code,"join the URB killer after callback release");
	}
	check(
		test.submit_result==0&&test.callbacks==1&&test.resubmit_result==EPERM,
		"kill prevents a completion callback from resubmitting its URB"
	);
	state->hold_submit=false;
	if(test.urb)usb_free_urb(test.urb);
}

static void test_urb_callback_resubmit(usb_test_state*state,usb_device*udev){
	urb_lifecycle_test test={
		.state=state,
		.udev=udev,
		.callback_entered=completion_initiator("usb-urb-resubmit-entered"),
		.callback_release=completion_initiator("usb-urb-resubmit-release"),
		.kill_started=completion_initiator("usb-urb-resubmit-kill-started"),
		.kill_done=completion_initiator("usb-urb-resubmit-kill-done"),
		.submit_done=completion_initiator("usb-urb-resubmit-done"),
	};
	test.urb=usb_alloc_urb();
	if(!test.urb){
		check(false,"allocate a URB for callback resubmission");
		return;
	}
	usb_fill_bulk_urb(
		test.urb,udev,0x81,test.buffer,sizeof(test.buffer),urb_lifecycle_callback,&test
	);
	test.submit_result=usb_submit_urb(test.urb);
	check(
		test.submit_result==0&&test.callbacks==2&&test.resubmit_result==0,
		"allow a completion callback to resubmit the same URB"
	);
	usb_free_urb(test.urb);
	(void)state;
}

static void test_urb_poison_waits(usb_test_state*state,usb_device*udev){
	urb_lifecycle_test test={
		.state=state,
		.udev=udev,
		.callback_entered=completion_initiator("usb-urb-poison-callback-entered"),
		.callback_release=completion_initiator("usb-urb-poison-callback-release"),
		.poison_started=completion_initiator("usb-urb-poison-started"),
		.poison_done=completion_initiator("usb-urb-poison-done"),
		.submit_done=completion_initiator("usb-urb-poison-submit-done"),
		.hold_callback=true,
	};
	bool submitted=false,submitter_started=false,poisoner_started=false,poison_started=false;
	int code;
	test.urb=usb_alloc_urb();
	if(!test.urb){
		check(false,"allocate a URB for the poison/callback lifetime race");
		return;
	}
	usb_fill_bulk_urb(
		test.urb,udev,0x81,test.buffer,sizeof(test.buffer),urb_lifecycle_callback,&test
	);
	completion_init(&state->submit_entered,"usb-urb-poison-submit-entered");
	completion_init(&state->submit_release,"usb-urb-poison-submit-release");
	state->hold_submit=true;
	test.submitter=task_create_kernel_ex("usb-urb-poison-submit",urb_submit_worker,&test,TASK_PRIORITY_DEFAULT,false);
	if(test.submitter){
		if(!task_start(test.submitter)){
			submitter_started=true;
			if(!selftest_wait_completion(&state->submit_entered)){
				submitted=true;
				state->hold_submit=false;
			}
			complete(&state->submit_release);
		}else task_free(test.submitter),test.submitter=NULL;
	}
	if(submitted&&!selftest_wait_completion(&test.callback_entered)){
		test.killer=task_create_kernel_ex("usb-urb-poison",urb_poison_worker,&test,TASK_PRIORITY_DEFAULT,false);
		if(test.killer){
			if(!task_start(test.killer)){
				poisoner_started=true;
				poison_started=!selftest_wait_completion(&test.poison_started);
			}else task_free(test.killer),test.killer=NULL;
		}
	}
	if(poison_started){
		check(
			wait_for_completion_timeout(&test.poison_done,20)==ETIMEDOUT,
			"usb_poison_urb waits for an active completion callback"
		);
		check(wait_for_urb_reject(test.urb),"usb_poison_urb rejects callback resubmission while draining");
		check(test.poisoner_ref_acquired,"the concurrent poisoner holds a URB owner reference");
	}
	complete(&test.callback_release);
	complete(&state->submit_release);
	if(test.submitter&&submitter_started){
		code=task_join(test.submitter,NULL);
		check(!code,"join the submitter after URB poison");
	}
	if(test.killer&&poisoner_started){
		code=task_join(test.killer,NULL);
		check(!code,"join the URB poisoner after callback release");
	}
	check(
		poison_started&&test.submit_result==0&&test.callbacks==1&&test.resubmit_result==EPERM,
		"poison prevents completion callback resubmission"
	);
	check(usb_submit_urb(test.urb)==EPERM,"poisoned URBs reject submission with EPERM");
	usb_unpoison_urb(test.urb);
	check(!usb_submit_urb(test.urb),"unpoisoned URBs can be submitted again");
	state->hold_submit=false;
	usb_free_urb(test.urb);
}

static void test_urb_callback_free(usb_device*udev){
	urb_lifecycle_test test={.udev=udev};
	test.urb=usb_alloc_urb();
	if(!test.urb){
		check(false,"allocate a URB for callback release");
		return;
	}
	usb_fill_bulk_urb(
		test.urb,udev,0x81,test.buffer,sizeof(test.buffer),urb_free_callback,&test
	);
	test.submit_result=usb_submit_urb(test.urb);
	check(
		test.submit_result==0&&test.callbacks==1&&test.callback_freed,
		"defer URB release when a completion callback frees the URB"
	);
}

static void test_urb_callback_free_kill(usb_test_state*state,usb_device*udev){
	urb_lifecycle_test test={
		.state=state,
		.udev=udev,
		.kill_started=completion_initiator("usb-urb-free-kill-started"),
		.kill_done=completion_initiator("usb-urb-free-kill-done"),
		.submit_done=completion_initiator("usb-urb-free-kill-submit-done"),
	};
	bool killer_started=false,killer_ready=false;
	int code;
	test.urb=usb_alloc_urb();
	if(!test.urb){
		check(false,"allocate a URB for callback release concurrent with kill");
		return;
	}
	usb_fill_bulk_urb(
		test.urb,udev,0x81,test.buffer,sizeof(test.buffer),urb_free_callback,&test
	);
	test.killer=task_create_kernel_ex("usb-urb-free-kill",urb_kill_after_submit_worker,&test,TASK_PRIORITY_DEFAULT,false);
	if(test.killer){
		if(!task_start(test.killer)){
			killer_started=true;
			if(!selftest_wait_completion(&test.kill_started))killer_ready=true;
			else
				check(false,"start the URB killer while its owner reference is held");
		}else task_free(test.killer),test.killer=NULL;
	}
	if(!killer_ready){
		if(test.killer&&killer_started){
			complete(&test.submit_done);
			(void)task_join(test.killer,NULL);
		}
		usb_free_urb(test.urb);
		return;
	}
	test.submit_result=usb_submit_urb(test.urb);
	complete(&test.submit_done);
	if(test.killer){
		code=task_join(test.killer,NULL);
		check(!code,"join the killer after callback-side owner release");
	}
	check(
		test.killer_ref_acquired&&test.submit_result==0&&
		test.callbacks==1&&test.callback_freed,
		"keep the URB alive for kill after its completion callback drops the owner reference"
	);
	test.urb=NULL;
	state->hold_submit=false;
}

void test_usb_urb_lifecycle(usb_test_state*state,usb_device*udev){
	if(!state||!udev)return;
	test_urb_kill_waits(state,udev);
	test_urb_callback_resubmit(state,udev);
	test_urb_poison_waits(state,udev);
	test_urb_callback_free_kill(state,udev);
	test_urb_callback_free(udev);
}
