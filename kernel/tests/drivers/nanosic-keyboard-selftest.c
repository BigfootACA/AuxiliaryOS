/* SPDX-License-Identifier: GPL-2.0-only */

#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<kernel/interaction/input/input.h>
#include<kernel/task/task-api.h>
#include<kernel/task/signal.h>
#include<kernel/task/sync.h>
#include<kernel/time/timer.h>
#include<kernel/connections/i2c.h>
#include"../../drivers/interaction/input/keyboard/nanosic-keyboard/nanosic.h"
#undef TAG
#define TAG "nanosic-keyboard-selftest"

static bool nanosic_debounce_test(void){
	static nanosic nano;
	uint8_t report[10]={
		[2]=NANOSIC_DEV_KEYBOARD,[3]=0x80,[4]=0xa2,
	};
	uint64_t attached_deadline,detached_deadline;
	bool attached=false;
	unsigned failures=0;
	memzero(&nano,sizeof(nano));
	spinlock_init(&nano.attach_lock);
	nano.attach_wait=(wait_queue)wait_queue_initiator("nanosic-selftest");
	mutex_init(&nano.state_lock,"nanosic-selftest-state");
	report[9]=NANOSIC_ATTACH_CONNECTED;
	nanosic_vendor_report(&nano,report,sizeof(report));
	if(nano.attach_state!=NANOSIC_ATTACH_CONNECTED||!nano.attach_pending||
		!nano.attach_value)failures++;
	attached_deadline=nano.attach_deadline_ms;
	nanosic_vendor_report(&nano,report,sizeof(report));
	if(nano.attach_deadline_ms!=attached_deadline)failures++;
	if(nanosic_attach_debounce_ready(attached_deadline-1U,
		&nano.attach_pending,&nano.attach_value,&nano.attach_deadline_ms,
		&attached)||!nano.attach_pending||!nano.attach_value)failures++;
	report[9]=0;
	nanosic_vendor_report(&nano,report,sizeof(report));
	detached_deadline=nano.attach_deadline_ms;
	if(nano.attach_state||!nano.attach_pending||nano.attach_value||
		detached_deadline<attached_deadline)failures++;
	if(nanosic_attach_debounce_ready(detached_deadline-1U,
		&nano.attach_pending,&nano.attach_value,&nano.attach_deadline_ms,
		&attached)||!nano.attach_pending)failures++;
	if(!nanosic_attach_debounce_ready(detached_deadline,
		&nano.attach_pending,&nano.attach_value,&nano.attach_deadline_ms,
		&attached)||attached||nano.attach_pending)failures++;
	return failures==0;
}

static bool nanosic_wait_error_test(void){
	static nanosic nano;
	uint64_t runtime;
	bool ok=false;
	memzero(&nano,sizeof(nano));
	spinlock_init(&nano.irq_lock);
	nano.irq_wait=(wait_queue)wait_queue_initiator("nanosic-selftest-irq");
	spinlock_init(&nano.attach_lock);
	nano.attach_wait=(wait_queue)wait_queue_initiator("nanosic-selftest-attach");
	mutex_init(&nano.io_lock,"nanosic-selftest-io");
	mutex_init(&nano.state_lock,"nanosic-selftest-state");
	nano.keyboard.detached=true;
	if(nanosic_start_attach_worker(&nano))goto out;
	if(!(nano.attach_worker->signals=signal_state_new()))goto stop;
	if(signal_send(nano.attach_worker,SIGUSR1,SI_KERNEL,0))goto stop;
	task_msleep(100);
	runtime=task_runtime_milliseconds(nano.attach_worker);
	if(runtime>=50){
		log_error("nanosic wait error: worker spun for %llu ms",
			(unsigned long long)runtime);
		goto stop;
	}
	nanosic_attach_report(&nano,NANOSIC_ATTACH_CONNECTED);
	task_msleep(250);
	if(nano.keyboard.detached){
		log_error("nanosic wait error: pending attach did not wake");
		goto stop;
	}
	ok=true;
stop:
	if(nanosic_stop_attach_worker(&nano))ok=false;
out:
	return ok;
}

static nanosic nanosic_race;
static completion nanosic_race_paused;
static completion nanosic_race_continue;
static bool nanosic_race_armed;
static uint8_t nanosic_race_frame[NANOSIC_FRAME_LEN];

static bool nanosic_race_match(input_dev*dev,void*data){
	(void)data;
	return dev==&nanosic_race.keyboard;
}

static void nanosic_race_event(
	input_dev*dev,unsigned type,unsigned code,int value,void*data
){
	(void)dev;(void)data;
	if(!nanosic_race_armed||type!=EV_KEY||code!=KEY_A||value!=1)return;
	nanosic_race_armed=false;
	complete(&nanosic_race_paused);
	wait_for_completion_uninterruptible(&nanosic_race_continue);
}

static input_handler nanosic_race_handler={
	.match=nanosic_race_match,
	.event=nanosic_race_event,
};

static uint32_t nanosic_i2c_functionality(i2c_adapter*adapter){
	(void)adapter;
	return I2C_FUNC_I2C;
}

static int nanosic_i2c_transfer(
	i2c_adapter*adapter,i2c_msg*messages,int count,int*done
){
	(void)adapter;
	for(int index=0;index<count;index++){
		if(!(messages[index].flags&I2C_M_RD))continue;
		if(messages[index].len>sizeof(nanosic_race_frame))return EIO;
		memcpy(messages[index].buf,nanosic_race_frame,messages[index].len);
	}
	*done=count;
	return 0;
}

static const i2c_algorithm nanosic_i2c_algorithm={
	.master_xfer=nanosic_i2c_transfer,
	.functionality=nanosic_i2c_functionality,
};

static void nanosic_race_frame_init(void){
	memzero(nanosic_race_frame,sizeof(nanosic_race_frame));
	nanosic_race_frame[0]=NANOSIC_FRAME_MAGIC;
	nanosic_race_frame[2]=0x39;
	nanosic_race_frame[3]=NANOSIC_ID_KEYBOARD;
	nanosic_race_frame[6]=0x04;
}

static bool nanosic_release_race_test(void){
	static i2c_adapter adapter;
	static i2c_client client;
	task*irq_task=NULL;
	bool handler_registered=false,keyboard_registered=false,attach_started=false;
	bool ok=false;
	uintn_t flags;
	int code=0;
	memzero(&nanosic_race,sizeof(nanosic_race));
	completion_init(&nanosic_race_paused,"nanosic-race-paused");
	completion_init(&nanosic_race_continue,"nanosic-race-continue");
	nanosic_race_armed=true;
	spinlock_init(&nanosic_race.irq_lock);
	nanosic_race.irq_wait=(wait_queue)wait_queue_initiator("nanosic-selftest-irq");
	spinlock_init(&nanosic_race.attach_lock);
	nanosic_race.attach_wait=(wait_queue)wait_queue_initiator("nanosic-selftest-attach");
	mutex_init(&nanosic_race.io_lock,"nanosic-selftest-io");
	mutex_init(&nanosic_race.state_lock,"nanosic-selftest-state");
	adapter=(i2c_adapter){
		.name="nanosic-selftest",
		.nr=-1,
		.algo=&nanosic_i2c_algorithm,
		.retries=0,
		.timeout_ms=100,
	};
	client=(i2c_client){
		.name="nanosic-selftest",
		.addr=0x50,
		.adapter=&adapter,
	};
	nanosic_race.client=&client;
	nanosic_race.ready=true;
	nanosic_race.attach_state=NANOSIC_ATTACH_CONNECTED;
	nanosic_race.keyboard=(input_dev){
		.name="nanosic-selftest-keyboard",
		.kind=INPUT_DEVICE_KEYBOARD,
	};
	if(input_set_capability(&nanosic_race.keyboard,EV_KEY,KEY_A))goto out;
	nanosic_race_frame_init();
	if(i2c_add_adapter(&adapter))goto out;
	if(input_register_device(&nanosic_race.keyboard))goto out;
	keyboard_registered=true;
	if(input_register_handler(&nanosic_race_handler))goto out;
	handler_registered=true;
	if(nanosic_start_attach_worker(&nanosic_race))goto out;
	attach_started=true;
	nanosic_race.irq_pending=true;
	irq_task=task_create_kernel_ex(
		"nanosic-selftest-irq",nanosic_irq_thread,&nanosic_race,
		TASK_PRIORITY_DEFAULT,false
	);
	if(!irq_task||task_start(irq_task)){
		if(irq_task)task_free(irq_task);
		irq_task=NULL;
		goto out;
	}
	if(wait_for_completion_timeout(&nanosic_race_paused,1000)){
		log_error("nanosic release race: IRQ report never paused");
		complete(&nanosic_race_continue);
		goto stop_threads;
	}
	if(!nanosic_attach_report(&nanosic_race,0)){
		log_error("nanosic release race: detach report was not queued");
		complete(&nanosic_race_continue);
		goto stop_threads;
	}
	task_msleep(250);
	complete(&nanosic_race_continue);
	task_msleep(20);
	if(nanosic_stop_attach_worker(&nanosic_race))goto stop_threads;
	attach_started=false;
	flags=spinlock_lock_irqsave(&nanosic_race.irq_lock);
	nanosic_race.irq_stopping=true;
	wait_queue_wake_all(&nanosic_race.irq_wait);
	spinlock_unlock_irqrestore(&nanosic_race.irq_lock,flags);
	if(task_join(irq_task,&code)||code){
		irq_task=NULL;
		goto out;
	}
	irq_task=NULL;
	if(nanosic_race.keys[0]||
		(nanosic_race.keyboard.keystate[KEY_A/64U]&BIT(KEY_A%64U))){
		log_error("nanosic release race: KEY_A remained stuck after detach");
		goto out;
	}
	ok=true;
	goto out;
stop_threads:
	if(irq_task){
		flags=spinlock_lock_irqsave(&nanosic_race.irq_lock);
		nanosic_race.irq_stopping=true;
		wait_queue_wake_all(&nanosic_race.irq_wait);
		spinlock_unlock_irqrestore(&nanosic_race.irq_lock,flags);
		(void)task_join(irq_task,NULL);
		irq_task=NULL;
	}
out:
	if(attach_started)(void)nanosic_stop_attach_worker(&nanosic_race);
	if(handler_registered)(void)input_unregister_handler(&nanosic_race_handler);
	if(keyboard_registered)(void)input_unregister_device(&nanosic_race.keyboard);
	if(adapter.registered)(void)i2c_del_adapter(&adapter);
	return ok;
}

static int nanosic_keyboard_selftest(void){
	unsigned failures=0;
	if(!nanosic_debounce_test()){
		failures++;
		log_error("nanosic debounce: FAIL");
	}
	if(!nanosic_wait_error_test()){
		failures++;
		log_error("nanosic wait error handling: FAIL");
	}
	if(!nanosic_release_race_test()){
		failures++;
		log_error("nanosic release serialization: FAIL");
	}
	log_info("nanosic attach debounce selftest: %s",failures?"FAIL":"PASS");
	return failures?EINVAL:0;
}

REGISTER_DRIVER_SELFTEST(
	nanosic_keyboard,"nanosic-keyboard","Nanosic attach debounce",nanosic_keyboard_selftest,
	SELFTEST_DEFAULT
);
