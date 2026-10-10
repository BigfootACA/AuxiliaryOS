/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-input-test"
#include"input-test-private.h"

typedef struct input_unplug_job{
	input_dev*device;
	int result;
	bool done;
}input_unplug_job;

static int unplug(void*argument){
	input_unplug_job*job=argument;
	job->result=input_unregister_device(job->device);
	__atomic_store_n(&job->done,true,__ATOMIC_RELEASE);
	return job->result;
}

static bool unplug_live(efi_input_test_context*context){
	input_unplug_job job={.device=context->devices[EFI_INPUT_TEST_MOUSE]};
	task*child=task_create_kernel_ex("efi-input-unplug",unplug,&job,TASK_PRIORITY_DEFAULT,false);
	if(!efi_input_test_check(child!=NULL,"create a bounded input unregistration task while both Runtimes remain live"))return false;
	if(task_start(child)){
		efi_input_test_check(false,"start input unregistration task");
		task_free(child);
		return false;
	}
	uint64_t deadline=timer_read_milliseconds()+3000;
	while(!__atomic_load_n(&job.done,__ATOMIC_ACQUIRE)&&timer_read_milliseconds()<deadline)task_msleep(1);
	bool finished=__atomic_load_n(&job.done,__ATOMIC_ACQUIRE);
	efi_input_test_check(finished,"actual input unregister completes while private EFI endpoint subscriptions remain alive");
	if(!finished)for(efi_input_test_runtime runtime=EFI_INPUT_TEST_A;runtime<EFI_INPUT_TEST_RUNTIME_COUNT;runtime++){
		efi_input_test_destroy(context->domains[runtime]);
		context->domains[runtime]=NULL;
		memzero(context->views[runtime],sizeof(context->views[runtime]));
	}
	int code=-1;
	efi_input_test_check(!task_join(child,&code)&&!code&&!job.result,"input unregistration task exits cleanly after backend users drain");
	return finished&&!job.result;
}

void efi_input_test_hotplug(efi_input_test_context*context){
	efi_input_device*old[EFI_INPUT_TEST_RUNTIME_COUNT]={
		context->views[EFI_INPUT_TEST_A][EFI_INPUT_TEST_MOUSE],context->views[EFI_INPUT_TEST_B][EFI_INPUT_TEST_MOUSE],
	};
	uint64_t old_id=context->ids[EFI_INPUT_TEST_MOUSE];
	if(!unplug_live(context))return;
	input_record*record=zalloc(sizeof(*record));
	if(!efi_input_test_check(record!=NULL,"allocate a detached endpoint metadata snapshot"))return;
	efi_input_test_check(
		!input_endpoint_record_get(context->endpoints[EFI_INPUT_TEST_MOUSE],record)&&record->id==old_id&&!record->connected,
		"pinned copied metadata remains readable after hardware unregistration without retaining the input_dev"
	);
	uint64_t generation=input_inventory_generation();
	for(efi_input_test_runtime runtime=EFI_INPUT_TEST_A;runtime<EFI_INPUT_TEST_RUNTIME_COUNT;runtime++){
		efi_input_test_check(
			!efi_input_test_find(context->domains[runtime],old_id,generation),
			"deferred inventory discovery removes the unplugged endpoint from present devices"
		);
		uint64_t args[8]={old[runtime]->addresses[EFI_INPUT_INTERFACE_RELATIVE],context->pages[runtime]+EFI_INPUT_TEST_STATE_OFFSET};
		efi_input_test_check(
			efi_provider_invoke(context->domains[runtime],EFI_PROVIDER_INPUT,EFI_INPUT_RELATIVE_GET_STATE,args)==EFI_DEVICE_ERROR,
			"a cached private interface reports DEVICE_ERROR after actual physical removal"
		);
	}
	input_dev*device=context->devices[EFI_INPUT_TEST_MOUSE];
	if(!efi_input_test_check(!input_register_device(device),"re-register the same retained hardware owner as a new endpoint"))goto done;
	input_endpoint*replacement=input_endpoint_ref(device->endpoint);
	if(!efi_input_test_check(
		replacement&&!input_endpoint_record_get(replacement,record)&&record->connected&&record->id!=old_id,
		"re-registration creates a fresh endpoint identity rather than reviving the tombstone"
	)){
		input_endpoint_put(replacement);
		goto done;
	}
	input_endpoint_put(context->endpoints[EFI_INPUT_TEST_MOUSE]);
	context->endpoints[EFI_INPUT_TEST_MOUSE]=replacement;
	context->ids[EFI_INPUT_TEST_MOUSE]=record->id;
	generation=input_inventory_generation();
	bool found=true;
	for(efi_input_test_runtime runtime=EFI_INPUT_TEST_A;runtime<EFI_INPUT_TEST_RUNTIME_COUNT;runtime++){
		efi_input_device*view=efi_input_test_find(context->domains[runtime],record->id,generation);
		if(!efi_input_test_check(
			view&&view!=old[runtime]&&view->handle!=old[runtime]->handle&&
			view->addresses[EFI_INPUT_INTERFACE_RELATIVE]!=old[runtime]->addresses[EFI_INPUT_INTERFACE_RELATIVE],
			"deferred re-registration publishes a separate Handle and interface while the old tombstone stays private"
		))found=false;
		context->views[runtime][EFI_INPUT_TEST_MOUSE]=view;
	}
	if(!found)goto done;
	input_event(device,EV_REL,REL_X,9);
	input_event(device,EV_KEY,BTN_LEFT,1);
	if(!efi_input_test_sync(context,EFI_INPUT_TEST_MOUSE))goto done;
	uint64_t args[8]={old[EFI_INPUT_TEST_A]->addresses[EFI_INPUT_INTERFACE_RELATIVE],context->pages[EFI_INPUT_TEST_A]+EFI_INPUT_TEST_STATE_OFFSET};
	efi_input_test_check(
		efi_provider_invoke(context->domains[EFI_INPUT_TEST_A],EFI_PROVIDER_INPUT,EFI_INPUT_RELATIVE_GET_STATE,args)==EFI_DEVICE_ERROR,
		"the old cached This cannot consume new input after the same hardware owner is re-registered"
	);
	efi_simple_pointer_state state={0};
	efi_input_test_check(
		!efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_MOUSE,EFI_INPUT_RELATIVE_GET_STATE,&state,sizeof(state))&&
		state.rel_move_x==9&&state.left_btn,
		"the newly published interface receives actual movement and buttons after hotplug"
	);
done:
	free(record);
}
