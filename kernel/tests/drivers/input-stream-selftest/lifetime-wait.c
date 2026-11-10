/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/tests/selftest.h>
#include<kernel/core/kernel.h>
#include"input-stream-fixture.h"
#include<errno.h>
#include<kernel/task/exec.h>
#include<kernel/time/timer.h>

typedef struct input_stream_wait_fixture{
	input_stream_fixture*fixture;
	completion entered;
	completion done;
	int result;
}input_stream_wait_fixture;

static task*start_thread(const char*name,runnable_t*entry,input_stream_wait_fixture*context,task**pin){
	task*thread=task_create_kernel_ex(name,entry,context,TASK_PRIORITY_DEFAULT,false);
	if(!input_stream_test_check(thread!=NULL,"create generic input lifecycle worker"))return NULL;
	*pin=task_get(thread);
	if(!*pin){
		input_stream_test_check(false,"retain generic input lifecycle worker");
		user_task_discard(thread);
		return NULL;
	}
	if(task_start(thread)){
		input_stream_test_check(false,"start generic input lifecycle worker");
		user_task_discard(thread);
		task_put(*pin);
		*pin=NULL;
		return NULL;
	}
	return thread;
}

static void join_thread(task*thread,task*pin){
	int code=-1;
	int r;
	do{
		r=selftest_task_join(thread,&code);
	}while(r==EINTR);
	input_stream_test_check(r==0&&code==0,"join generic input lifecycle worker");
	task_put(pin);
}

static int wait_stream(void*context){
	input_stream_wait_fixture*waiting=context;
	complete_all(&waiting->entered);
	waiting->result=input_stream_wait(waiting->fixture->subscriptions[0],selftest_wait_budget());
	if(waiting->result==ETIMEDOUT)
		panic("selftest wait failed: input stream publishes a completed physical report; last result=%d ready=0",waiting->result);
	complete_all(&waiting->done);
	return 0;
}

static int output_stream(void*context){
	input_stream_wait_fixture*waiting=context;
	waiting->result=input_endpoint_output(waiting->fixture->endpoint,EV_LED,LED_CAPSL,0);
	complete_all(&waiting->done);
	return 0;
}

static int unregister_stream(void*context){
	input_stream_wait_fixture*waiting=context;
	complete_all(&waiting->entered);
	waiting->result=input_unregister_device(&waiting->fixture->dev);
	complete_all(&waiting->done);
	return 0;
}

static void context_init(input_stream_wait_fixture*context,input_stream_fixture*fixture){
	context->fixture=fixture;
	context->result=EINPROGRESS;
	completion_init(&context->entered,"input-stream-worker-entered");
	completion_init(&context->done,"input-stream-worker-done");
}

static void test_guarded_wait(input_stream_fixture*fixture){
	input_stream_wait_fixture waiting;
	task*pin=NULL;
	input_stream_fixture_reset(fixture);
	input_stream_test_check(input_stream_wait(fixture->subscriptions[0],0)==ETIMEDOUT,"empty zero-timeout stream wait never queues the caller");
	uint64_t before=timer_read_milliseconds();
	int r=input_stream_wait(fixture->subscriptions[0],10);
	uint64_t after=timer_read_milliseconds();
	input_stream_test_check(r==ETIMEDOUT&&after>=before+8,"guarded stream wait observes its bounded timeout");
	context_init(&waiting,fixture);
	task*thread=start_thread("input-stream-wait-test",wait_stream,&waiting,&pin);
	if(!thread)return;
	input_stream_test_check(selftest_wait_completion(&waiting.entered)==0,"waiter enters before a physical report");
	input_report_rel(&fixture->dev,REL_X,5);
	input_stream_test_check(wait_for_completion_timeout(&waiting.done,10)==ETIMEDOUT,"partial physical frame cannot wake a ready-frame waiter");
	input_sync(&fixture->dev);
	join_thread(thread,pin);
	input_stream_test_check(waiting.result==0,"SYN_REPORT wakes a guarded stream wait without a lost transition");
	input_stream_test_check(input_stream_wait(fixture->subscriptions[0],0)==0,"completed frames stay level-ready until consumed");
}

static bool wait_for_disconnect(input_stream_fixture*fixture){
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when input_endpoint_state_get(fixture->endpoint,&fixture->state)==0&&fixture->state.disconnected",__FILE__,__LINE__);
		do{
			if(input_endpoint_state_get(fixture->endpoint,&fixture->state)==0&&fixture->state.disconnected)return true;
			task_msleep(1);
		}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	return false;
}

static void test_output_pin_and_unplug(input_stream_fixture*fixture){
	input_stream_wait_fixture output,removal;
	task*output_pin=NULL,*removal_pin=NULL;
	input_subscription_status status;
	size_t count=0;
	input_stream_fixture_reset(fixture);
	input_report_rel(&fixture->dev,REL_X,44);
	input_sync(&fixture->dev);
	input_stream_test_check(
		input_stream_reset(fixture->subscriptions[0],UINT32_MAX,
		&fixture->state)==0,
		"prepare empty waiter while another cursor retains a completed frame"
	);
	context_init(&output,fixture);
	context_init(&removal,fixture);
	completion_reinit(&fixture->output_entered);
	completion_reinit(&fixture->output_release);
	__atomic_store_n(&fixture->hold_output,true,__ATOMIC_RELEASE);
	task*writer=start_thread("input-stream-output-test",output_stream,&output,&output_pin);
	if(!writer){
		__atomic_store_n(&fixture->hold_output,false,__ATOMIC_RELEASE);
		return;
	}
	input_stream_test_check(selftest_wait_completion(&fixture->output_entered)==0,"actual input output callback is active before removal");
	uintn_t flags=spinlock_lock_irqsave(&fixture->dev.event_lock);
	unsigned users=fixture->dev.users;
	spinlock_unlock_irqrestore(&fixture->dev.event_lock,flags);
	input_stream_test_check(users>=2,"endpoint output retains only short backing pins through the real core callback");
	task*remover=start_thread("input-stream-unplug-test",unregister_stream,&removal,&removal_pin);
	if(!remover){
		complete_all(&fixture->output_release);
		join_thread(writer,output_pin);
		__atomic_store_n(&fixture->hold_output,false,__ATOMIC_RELEASE);
		return;
	}
	input_stream_test_check(selftest_wait_completion(&removal.entered)==0,"device unregister worker enters");
	input_stream_test_check(wait_for_disconnect(fixture),"unplug publishes disconnection while active output drains");
	input_stream_test_check(wait_for_completion_timeout(&removal.done,10)==ETIMEDOUT,"hardware teardown waits for the active short output pin");
	input_stream_test_check(input_stream_wait(fixture->subscriptions[0],0)==ENODEV,"empty retained subscriber observes unplug immediately");
	input_stream_test_check(input_endpoint_output(fixture->endpoint,EV_LED,LED_CAPSL,1)==ENODEV,"detached endpoint rejects new output without touching backing");
	complete_all(&fixture->output_release);
	join_thread(writer,output_pin);
	join_thread(remover,removal_pin);
	__atomic_store_n(&fixture->hold_output,false,__ATOMIC_RELEASE);
	fixture->registered=removal.result!=0;
	input_stream_test_check(output.result==0&&removal.result==0,"output drains and device unregister completes despite retained subscriptions");
	if(fixture->registered)return;
	input_stream_test_check(
		input_endpoint_record_get(fixture->endpoint,&fixture->record)==0&&!fixture->record.connected&&
		input_endpoint_get_by_id(fixture->record.id)==NULL,
		"detached metadata remains owned but its endpoint ID leaves the live inventory"
	);
	input_stream_test_check(
		input_stream_status(fixture->subscriptions[1],&status)==0&&status.disconnected&&status.available==2&&
		input_stream_read(fixture->subscriptions[1],fixture->events,ARRAY_SIZE(fixture->events),&count)==0&&count==2&&fixture->events[0].value==44,
		"completed frames survive unplug without retaining hardware"
	);
	input_stream_test_check(input_stream_read(fixture->subscriptions[1],fixture->events,1,&count)==ENODEV&&!count,"drained disconnected streams report removal");
	input_stream_test_check(
		input_stream_reset(fixture->subscriptions[0],UINT32_MAX,
		&fixture->state)==0&&fixture->state.disconnected,
		"retained state resync is safe after hardware teardown"
	);
}

static void test_re_registration(input_stream_fixture*fixture){
	if(fixture->registered)return;
	uint64_t old_id=fixture->record.id;
	uint64_t old_generation=fixture->record.generation;
	int r=input_register_device(&fixture->dev);
	if(!input_stream_test_check(r==0,"re-register the same input backing after full teardown"))return;
	fixture->registered=true;
	input_endpoint*endpoint=input_endpoint_ref(fixture->dev.endpoint);
	if(!input_stream_test_check(endpoint!=NULL,"retain newly registered endpoint"))return;
	input_subscription*subscription=NULL;
	input_subscription_status status;
	size_t count=0;
	input_stream_test_check(
		input_endpoint_record_get(endpoint,&fixture->record)==0&&fixture->record.connected&&fixture->record.id!=old_id&&
		fixture->record.generation>old_generation,
		"re-registration allocates a new ID and a fresh inventory generation"
	);
	input_stream_test_check(
		input_endpoint_output(fixture->endpoint,EV_LED,LED_CAPSL,0)==ENODEV,
		"old metadata cannot accidentally reconnect to reused hardware memory"
	);
	r=input_stream_subscribe(endpoint,4,NULL,NULL,&subscription,&fixture->state);
	if(input_stream_test_check(r==0&&!fixture->state.disconnected&&fixture->state.sequence==0,"new subscribers start from the fresh device event cursor")){
		input_report_key(&fixture->dev,KEY_A,true);
		input_sync(&fixture->dev);
		input_stream_test_check(
			input_stream_read(subscription,fixture->events,ARRAY_SIZE(fixture->events),&count)==0&&count==2&&fixture->events[0].sequence==0,
			"reused hardware publishes original events only to its new endpoint"
		);
		input_stream_test_check(
			input_stream_status(fixture->subscriptions[0],&status)==0&&status.disconnected&&!status.available,
			"old subscriptions remain disconnected after backing reuse"
		);
	}
	input_stream_unsubscribe(subscription);
	input_endpoint_put(endpoint);
}

void input_stream_test_wait_and_lifetime(input_stream_fixture*fixture){
	test_guarded_wait(fixture);
	test_output_pin_and_unplug(fixture);
	test_re_registration(fixture);
}
