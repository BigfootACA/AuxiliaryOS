/* SPDX-License-Identifier: GPL-2.0-only */

#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include"../../drivers/interaction/input/keyboard/nanosic-keyboard/nanosic.h"
#undef TAG
#define TAG "nanosic-keyboard-selftest"

static int nanosic_keyboard_selftest(void){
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
		detached_deadline<=attached_deadline)failures++;
	if(nanosic_attach_debounce_ready(detached_deadline-1U,
		&nano.attach_pending,&nano.attach_value,&nano.attach_deadline_ms,
		&attached)||!nano.attach_pending)failures++;
	if(!nanosic_attach_debounce_ready(detached_deadline,
		&nano.attach_pending,&nano.attach_value,&nano.attach_deadline_ms,
		&attached)||attached||nano.attach_pending)failures++;
	log_info("nanosic attach debounce selftest: %s",failures?"FAIL":"PASS");
	return failures?EINVAL:0;
}

REGISTER_DRIVER_SELFTEST(
	nanosic_keyboard,"nanosic-keyboard","Nanosic attach debounce",nanosic_keyboard_selftest,
	SELFTEST_DEFAULT
);
