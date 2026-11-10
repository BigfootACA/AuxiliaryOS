/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-input-test"
#include<kernel/tests/selftest.h>
#include"input-test-private.h"

static const char*const names[EFI_INPUT_TEST_DEVICE_COUNT]={
	"efi-test-keyboard","efi-test-mouse","efi-test-tablet","efi-test-touchpad","efi-test-multitouch",
	"efi-test-pressure-pad","efi-test-untracked-pad","efi-test-joystick","efi-test-accelerometer",
};

static int output_event(input_dev*device,unsigned type,unsigned code,int value){
	efi_input_test_context*context=device->driver_data;
	if(type!=EV_LED||code>LED_MAX)return ENOTSUP;
	__atomic_fetch_add(&context->led_calls,1,__ATOMIC_RELAXED);
	if(value)__atomic_fetch_or(&context->led_mask,BIT(code),__ATOMIC_RELAXED);
	else __atomic_fetch_and(&context->led_mask,~BIT(code),__ATOMIC_RELAXED);
	return 0;
}

static int configure(input_dev*device,efi_input_test_device kind){
	int r;
	device->rep[REP_DELAY]=device->rep[REP_PERIOD]=60000;
	device->id=(input_id){BUS_VIRTUAL,0xc0de,(uint16_t)kind,1};
	if(kind==EFI_INPUT_TEST_KEYBOARD){
		device->kind=INPUT_DEVICE_KEYBOARD;
		for(unsigned code=KEY_ESC;code<BTN_MISC;code++)if((r=input_set_capability(device,EV_KEY,code)))return r;
		if((r=input_set_capability(device,EV_LED,LED_CAPSL)))return r;
		if((r=input_set_capability(device,EV_LED,LED_NUML)))return r;
		return input_set_capability(device,EV_LED,LED_SCROLLL);
	}
	if(kind==EFI_INPUT_TEST_MOUSE){
		device->kind=INPUT_DEVICE_MOUSE;
		if((r=input_set_capability(device,EV_REL,REL_X)))return r;
		if((r=input_set_capability(device,EV_REL,REL_Y)))return r;
		if((r=input_set_capability(device,EV_REL,REL_WHEEL)))return r;
		if((r=input_set_capability(device,EV_KEY,BTN_LEFT)))return r;
		return input_set_capability(device,EV_KEY,BTN_RIGHT);
	}
	if(kind==EFI_INPUT_TEST_MULTITOUCH){
		device->kind=INPUT_DEVICE_TOUCHPAD;
		if((r=input_mt_init_slots(device,3,INPUT_MT_POINTER)))return r;
		if((r=input_set_abs_params(device,ABS_MT_POSITION_X,-100,900,0,0,40)))return r;
		if((r=input_set_abs_params(device,ABS_MT_POSITION_Y,-200,800,0,0,50)))return r;
		if((r=input_set_abs_params(device,ABS_MT_PRESSURE,0,255,0,0,0)))return r;
		return input_set_capability(device,EV_KEY,BTN_RIGHT);
	}
	if((r=input_set_abs_params(device,ABS_X,-100,900,0,0,40)))return r;
	if((r=input_set_abs_params(device,ABS_Y,-200,800,0,0,50)))return r;
	if(kind==EFI_INPUT_TEST_JOYSTICK)return 0;
	if(kind==EFI_INPUT_TEST_ACCELEROMETER){
		device->kind=INPUT_DEVICE_TABLET;
		device->properties=INPUT_PROP_ACCELEROMETER;
		return input_set_capability(device,EV_KEY,BTN_LEFT);
	}
	device->kind=kind==EFI_INPUT_TEST_TABLET?INPUT_DEVICE_TABLET:INPUT_DEVICE_TOUCHPAD;
	device->properties=kind==EFI_INPUT_TEST_TABLET?INPUT_PROP_DIRECT:INPUT_PROP_POINTER;
	if((r=input_set_capability(device,EV_KEY,BTN_LEFT)))return r;
	if((r=input_set_capability(device,EV_KEY,BTN_RIGHT)))return r;
	if(kind==EFI_INPUT_TEST_UNTRACKED_PAD)return 0;
	if((r=input_set_abs_params(device,ABS_PRESSURE,0,255,0,0,0)))return r;
	if(kind==EFI_INPUT_TEST_PRESSURE_PAD)return 0;
	if((r=input_set_capability(device,EV_KEY,BTN_TOUCH)))return r;
	if(kind==EFI_INPUT_TEST_TOUCHPAD){
		if((r=input_set_capability(device,EV_KEY,KEY_A)))return r;
		return input_set_capability(device,EV_REL,REL_WHEEL);
	}
	return 0;
}

efi_input_device*efi_input_test_find(efi_domain*domain,uint64_t id,uint64_t generation){
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when !state OR current",__FILE__,__LINE__);
		do{
			efi_input_state*state=efi_provider_state(domain,EFI_PROVIDER_INPUT);
			if(!state)return NULL;
			mutex_lock_uninterruptible(&state->devices_lock);
			efi_input_device*found=NULL;
			bool current=state->inventory_generation!=UINT64_MAX&&state->inventory_generation>=generation;
			if(current)for(list*l=list_first(state->devices);l;l=list_next(l)){
				container_val(device,l,efi_input_device,node);
				if(device->record.id==id&&device->present){
					found=device;
					break;
				}
			}
			mutex_unlock(&state->devices_lock);
			if(current)return found;
			task_msleep(1);
		}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	return NULL;
}

bool efi_input_test_prepare(efi_input_test_context*context){
	for(efi_input_test_device kind=EFI_INPUT_TEST_KEYBOARD;kind<EFI_INPUT_TEST_DEVICE_COUNT;kind++){
		input_dev*device=zalloc(sizeof(*device));
		context->devices[kind]=device;
		if(!efi_input_test_check(device!=NULL,"allocate a disposable physical-input backend"))return false;
		device->name=names[kind];
		device->driver_data=context;
		device->output_event=output_event;
		if(!efi_input_test_check(!configure(device,kind)&&!input_register_device(device),"register actual input capabilities and endpoint"))return false;
		context->endpoints[kind]=input_endpoint_ref(device->endpoint);
		input_record*record=zalloc(sizeof(*record));
		if(!record)return efi_input_test_check(false,"allocate pinned endpoint metadata snapshot");
		int r=input_endpoint_record_get(context->endpoints[kind],record);
		context->ids[kind]=record->id;
		bool identified=!r&&record->connected&&!strcmp(record->name,names[kind])&&record->id;
		free(record);
		if(!efi_input_test_check(identified,"registered endpoint has a stable copied name and unique identity"))return false;
	}
	uint64_t generation=input_inventory_generation();
	for(efi_input_test_runtime runtime=EFI_INPUT_TEST_A;runtime<EFI_INPUT_TEST_RUNTIME_COUNT;runtime++){
		efi_domain*domain=efi_domain_create(9,EFI_EXECUTION_EL0);
		context->domains[runtime]=domain;
		if(!efi_input_test_check(domain&&!efi_execution_tables_create(domain),"create actual providers in an independent input Runtime"))return false;
		if(!efi_input_test_check(
			!efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&context->pages[runtime]),
			"allocate a genuinely owned writable EFI argument page"
		))return false;
		for(efi_input_test_device kind=EFI_INPUT_TEST_KEYBOARD;kind<EFI_INPUT_TEST_DEVICE_COUNT;kind++){
			efi_input_device*view=efi_input_test_find(domain,context->ids[kind],generation);
			context->views[runtime][kind]=view;
			if(kind==EFI_INPUT_TEST_JOYSTICK||kind==EFI_INPUT_TEST_ACCELEROMETER){
				if(!efi_input_test_check(!view||!view->absolute,"joystick and accelerometer axes do not expose AbsolutePointer"))return false;
			}else if(!efi_input_test_check(
				view&&!strcmp(view->record.name,names[kind]),"deferred discovery publishes the actual registered endpoint name and identity"
			))return false;
		}
	}
	if(!efi_input_test_check(
		!efi_domain_allocate_owned(context->domains[EFI_INPUT_TEST_A],efi_bs_data,1,VM_READ,&context->readonly),
		"allocate a real read-only guest page for destination permission rejection"
	))return false;
	return true;
}

void efi_input_test_destroy(efi_domain*domain){
	if(!domain)return;
	efi_input_test_check(!efi_domain_destroy(domain),"destroy input Runtime after provider/native calls drain");
	efi_domain_info info;
	efi_input_test_check(
		!efi_domain_query(domain,&info)&&info.state==EFI_DOMAIN_DEAD&&info.free_pages==info.pages,
		"input interfaces, owned stubs, readiness events and callbacks release all physical pages"
	);
	selftest_wait_while(__atomic_load_n(&domain->refs,__ATOMIC_ACQUIRE)!=1)task_msleep(1);
	efi_input_test_check(__atomic_load_n(&domain->refs,__ATOMIC_ACQUIRE)==1,"input worker and subscriptions do not retain a destroyed Runtime");
	efi_domain_unref(domain);
}

void efi_input_test_cleanup(efi_input_test_context*context){
	for(efi_input_test_runtime runtime=EFI_INPUT_TEST_A;runtime<EFI_INPUT_TEST_RUNTIME_COUNT;runtime++){
		efi_input_test_destroy(context->domains[runtime]);
		context->domains[runtime]=NULL;
		memzero(context->views[runtime],sizeof(context->views[runtime]));
	}
	for(efi_input_test_device kind=EFI_INPUT_TEST_KEYBOARD;kind<EFI_INPUT_TEST_DEVICE_COUNT;kind++){
		input_dev*device=context->devices[kind];
		if(device&&device->registered)efi_input_test_check(!input_unregister_device(device),"unregister input hardware before freeing its owner");
		input_endpoint_put(context->endpoints[kind]);
		free(device);
		context->devices[kind]=NULL;
		context->endpoints[kind]=NULL;
	}
}

bool efi_input_test_settle(efi_input_test_context*context,efi_input_test_device kind){
	input_dev*device=context->devices[kind];
	uintn_t flags=spinlock_lock_irqsave(&device->event_lock);
	uint64_t sequence=device->event_sequence;
	spinlock_unlock_irqrestore(&device->event_lock,flags);
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when complete",__FILE__,__LINE__);
		do{
			bool complete=true;
			for(efi_input_test_runtime runtime=EFI_INPUT_TEST_A;runtime<EFI_INPUT_TEST_RUNTIME_COUNT;runtime++){
				efi_input_device*view=context->views[runtime][kind];
				if(!view)continue;
				mutex_lock_uninterruptible(&view->lock);
				complete&=view->sample.sequence>=sequence;
				mutex_unlock(&view->lock);
			}
			if(complete)return true;
			task_msleep(1);
		}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	return efi_input_test_check(false,"input provider consumes every completed original event sequence");
}

bool efi_input_test_sync(efi_input_test_context*context,efi_input_test_device kind){
	input_sync(context->devices[kind]);
	return efi_input_test_settle(context,kind);
}

void efi_input_test_hold(efi_input_test_context*context,efi_input_test_device kind){
	for(efi_input_test_runtime runtime=EFI_INPUT_TEST_A;runtime<EFI_INPUT_TEST_RUNTIME_COUNT;runtime++){
		efi_input_device*view=context->views[runtime][kind];
		if(view)mutex_lock_uninterruptible(&view->lock);
	}
}

void efi_input_test_release(efi_input_test_context*context,efi_input_test_device kind){
	for(unsigned runtime=EFI_INPUT_TEST_RUNTIME_COUNT;runtime--;)if(context->views[runtime][kind])
		mutex_unlock(&context->views[runtime][kind]->lock);
}

efi_input_interface efi_input_test_interface(efi_input_method method){
	switch(method){
		case EFI_INPUT_BASIC_RESET:case EFI_INPUT_BASIC_READ:return EFI_INPUT_INTERFACE_BASIC;
		case EFI_INPUT_RELATIVE_RESET:case EFI_INPUT_RELATIVE_GET_STATE:return EFI_INPUT_INTERFACE_RELATIVE;
		case EFI_INPUT_ABSOLUTE_RESET:case EFI_INPUT_ABSOLUTE_GET_STATE:return EFI_INPUT_INTERFACE_ABSOLUTE;
		default:return EFI_INPUT_INTERFACE_EXTENDED;
	}
}

efi_status efi_input_test_call(
	efi_input_test_context*context,efi_input_test_runtime runtime,efi_input_test_device kind,efi_input_method method,uintn_t argument
){
	efi_input_device*view=context->views[runtime][kind];
	if(!view)return EFI_NOT_FOUND;
	uint64_t args[8]={view->addresses[efi_input_test_interface(method)],argument};
	return efi_provider_invoke(context->domains[runtime],EFI_PROVIDER_INPUT,method,args);
}

efi_status efi_input_test_read(
	efi_input_test_context*context,efi_input_test_runtime runtime,efi_input_test_device kind,efi_input_method method,void*output,size_t size
){
	uintn_t address=context->pages[runtime]+EFI_INPUT_TEST_STATE_OFFSET;
	efi_status status=efi_input_test_call(context,runtime,kind,method,address);
	if(output&&(status==EFI_SUCCESS||status==EFI_NOT_READY)){
		if(mm_copy_from_user(context->domains[runtime]->mm,output,address,size)){
			efi_input_test_check(false,"read genuine guest output state after invoking its private input interface");
			return EFI_DEVICE_ERROR;
		}
	}
	return status;
}

bool efi_input_test_reset(
	efi_input_test_context*context,efi_input_test_runtime runtime,efi_input_test_device kind,efi_input_method method
){
	return efi_input_test_check(!efi_input_test_call(context,runtime,kind,method,0),"Reset succeeds on the selected actual input protocol");
}
