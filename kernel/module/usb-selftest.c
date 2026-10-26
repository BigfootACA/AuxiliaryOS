/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "usb-bind-test"
#include"../drivers/usb/core/core/core-registration.h"
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>

static const uint8_t config[]={9,USB_DT_CONFIG,18,0,1,1,0,0x80,0,
	9,USB_DT_INTERFACE,0,0,0,0xfe,0,0,0};

typedef struct bind_test{
	usb_device dev;
	bool stop;
	unsigned binds,probes,busy;
	int error;
}bind_test;

static int decline(usb_interface*interface,const usb_device_id*id){
	(void)id;
	bind_test*state=container_of(interface->udev,bind_test,dev);
	usb_device replacement={.speed=USB_SPEED_FULL};
	state->probes++;
	if(usb_parse_configuration(&replacement,config,sizeof(config)))state->error=ENOMEM;
	else if(usb_replace_configuration(&state->dev,&replacement)!=EBUSY)state->error=EIO;
	usb_release_parsed_configuration(&replacement);
	task_yield();
	return ENODEV;
}

static int binder(void*data){
	bind_test*state=data;
	while(!__atomic_load_n(&state->stop,__ATOMIC_ACQUIRE)){
		spinlock_lock(&usb_lock);
		usb_interface*interface=state->dev.interfaces;
		spinlock_unlock(&usb_lock);
		if(usb_bind_interface(interface))state->error=EIO;
		state->binds++;
		task_yield();
	}
	return 0;
}

static int race(bind_test*state){
	state->stop=false;
	task*worker=task_create_kernel_ex("usb-bind-race",binder,state,TASK_PRIORITY_DEFAULT,false);
	if(!worker)return ENOMEM;
	int r=task_start(worker);
	if(r){task_free(worker);return r;}
	for(unsigned i=0;i<2048;i++){
		usb_device replacement={.speed=USB_SPEED_FULL};
		if((r=usb_parse_configuration(&replacement,config,sizeof(config))))break;
		do{
			r=usb_replace_configuration(&state->dev,&replacement);
			if(r==EBUSY)state->busy++,task_yield();
		}while(r==EBUSY);
		usb_release_parsed_configuration(&replacement);
		if(r)break;
		task_yield();
	}
	__atomic_store_n(&state->stop,true,__ATOMIC_RELEASE);
	if(task_join(worker,NULL))return EIO;
	return r?:state->error;
}

static int selftest(void){
	bind_test state={.dev={.speed=USB_SPEED_FULL,.users=1,.configuration_value=1}};
	static const usb_device_id ids[]={{.match_flags=USB_DEVICE_ID_MATCH_INT_CLASS,.bInterfaceClass=0xfe},{}};
	usb_driver driver={.name="usb-bind-decline",.id_table=ids,.probe=decline};
	int r=usb_parse_configuration(&state.dev,config,sizeof(config));
	if(r)return r;
	spinlock_lock(&usb_lock);
	state.dev.registered=true;
	state.dev.interfaces->registered=true;
	state.dev.interfaces->next=interfaces,interfaces=state.dev.interfaces;
	spinlock_unlock(&usb_lock);
	r=race(&state);
	unsigned unmatched=state.binds;
	if(!r)r=usb_register_driver(&driver);
	if(!r)r=race(&state);
	if(driver.registered&&usb_unregister_driver(&driver))r=EIO;
	spinlock_lock(&usb_lock);
	usb_interface**at;
	for(at=&interfaces;*at&&*at!=state.dev.interfaces;at=&(*at)->next);
	if(*at)*at=(*at)->next;
	state.dev.registered=false;
	spinlock_unlock(&usb_lock);
	if(!unmatched||state.binds==unmatched||!state.probes||state.dev.users!=1)r=EIO;
	usb_release_parsed_configuration(&state.dev);
	log_info("USB bind/replacement race: %u binds, %u declined, %u busy, result %d",
		state.binds,state.probes,state.busy,r);
	return r;
}
REGISTER_DRIVER_SELFTEST(usb_bind_race,"usb-bind-race","USB alias configuration lifetime",selftest,SELFTEST_DEFAULT);
