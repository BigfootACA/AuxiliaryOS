/* SPDX-License-Identifier: GPL-2.0-only */

#define TAG "nanosic-keyboard-selftest"
#include<defines.h>
#include<stdbool.h>
#include<errno.h>
#include<stdint.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>

extern void nanosic_attach_debounce_queue(
	uint64_t now,bool attached,bool*pending,bool*value,uint64_t*deadline
);
extern bool nanosic_attach_debounce_ready(
	uint64_t now,bool*pending,bool*value,uint64_t*deadline,bool*attached
);

static int nanosic_keyboard_selftest(void){
	bool pending=false,value=false,attached=false;
	uint64_t deadline=0;
	unsigned failures=0;
	nanosic_attach_debounce_queue(100,true,&pending,&value,&deadline);
	if(!pending||!value||deadline!=300)failures++;
	if(nanosic_attach_debounce_ready(299,&pending,&value,&deadline,&attached))failures++;
	nanosic_attach_debounce_queue(200,false,&pending,&value,&deadline);
	if(!pending||value||deadline!=400)failures++;
	if(nanosic_attach_debounce_ready(399,&pending,&value,&deadline,&attached))failures++;
	if(!nanosic_attach_debounce_ready(400,&pending,&value,&deadline,&attached)||
		attached||pending)failures++;
	log_info("nanosic attach debounce selftest: %s",failures?"FAIL":"PASS");
	return failures?EINVAL:0;
}

REGISTER_DRIVER_SELFTEST(
	nanosic_keyboard,"nanosic-keyboard","Nanosic attach debounce",nanosic_keyboard_selftest,
	SELFTEST_DEFAULT
);
