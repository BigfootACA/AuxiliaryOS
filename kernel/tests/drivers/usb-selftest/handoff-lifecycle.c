/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "usb-lifecycle-handoff-test"
#include"usb-selftest-private.h"
#include"../../../drivers/usb/core/usb-internal.h"
#include<kernel/core/device-handoff.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<stdlib.h>
#include<string.h>

static unsigned total_passed,total_failed,probe_count,disconnect_count;

static bool verify(bool success,const char*description){
	if(success)total_passed++;
	else total_failed++,log_error("FAIL: %s",description);
	return success;
}

static int child_worker(void*context){
	(*(unsigned*)context)++;
	return 0;
}

static int probe(usb_interface*interface,const usb_device_id*id){
	(void)id;
	probe_count++;
	device_handoff_plan*plan=device_handoff_prepare();
	verify(!plan&&errno==EBUSY,"a real class probe excludes machine snapshot before task publication closes");
	if(plan)(void)device_handoff_destroy(plan);
	unsigned executions=0;
	task*worker=task_create_kernel_ex("usb-probe-worker",child_worker,&executions,TASK_PRIORITY_DEFAULT,false);
	if(!verify(worker!=NULL,"a protected class probe can create its worker"))return ENOMEM;
	int error=task_start(worker);
	if(!verify(!error,"the probe worker starts while the handoff snapshot is refused")){
		task_free(worker);
		return error;
	}
	verify(!task_join(worker,NULL)&&executions==1,"the real probe worker executes and retires normally");
	usb_set_intfdata(interface,interface->udev);
	return 0;
}

static void disconnect(usb_interface*interface){
	disconnect_count++;
	device_handoff_plan*plan=device_handoff_prepare();
	verify(!plan&&errno==EBUSY,"disconnect callbacks also exclude machine snapshots");
	if(plan)(void)device_handoff_destroy(plan);
	usb_set_intfdata(interface,NULL);
}

static const usb_device_id ids[]={
	{
		.match_flags=USB_DEVICE_ID_MATCH_VENDOR|USB_DEVICE_ID_MATCH_PRODUCT|USB_DEVICE_ID_MATCH_INT_CLASS,
		.idVendor=0x1234,
		.idProduct=0x5678,
		.bInterfaceClass=USB_CLASS_VENDOR_SPEC,
	},
	{},
};

static int selftest(void){
	total_passed=total_failed=probe_count=disconnect_count=0;
	usb_driver owner={.name="usb-handoff-owner",.id_table=ids,.probe=probe,.disconnect=disconnect};
	usb_driver late={.name="usb-handoff-late",.id_table=ids,.probe=probe,.disconnect=disconnect};
	usb_test_state*state=zalloc(sizeof(*state)),*spare=zalloc(sizeof(*spare));
	usb_device*udev=NULL,*discovered=NULL;
	device_handoff_plan*plan=NULL;
	if(!verify(state&&spare,"allocate independent USB lifecycle fixtures"))goto done;
	state->hcd.ops=&test_hcd_ops;
	state->hcd.data=state;
	spare->hcd.ops=&test_hcd_ops;
	spare->hcd.data=spare;
	strlcpy(state->hcd.bus.name,"usb-handoff-lifecycle",sizeof(state->hcd.bus.name));
	strlcpy(spare->hcd.bus.name,"usb-handoff-spare",sizeof(spare->hcd.bus.name));
	if(!verify(!usb_register_hcd(&state->hcd)&&!usb_register_driver(&owner),"register a host and actual class driver"))goto done;
	if(!verify(!usb_enumerate_device(&state->hcd,NULL,1,USB_SPEED_FULL,&discovered),"enumeration completes the protected probe"))goto done;
	udev=usb_get_device(discovered);
	if(!verify(udev&&probe_count==1&&udev->interfaces[0].driver==&owner,"the protected interface remains bound"))goto done;
	if(!verify(!usb_hcd_begin_enumeration(&state->hcd),"retain an in-flight enumeration transaction"))goto done;
	plan=device_handoff_prepare();
	verify(!plan&&errno==EBUSY,"enumeration excludes a snapshot even between its individual USB requests");
	if(plan)(void)device_handoff_destroy(plan),plan=NULL;
	usb_hcd_end_enumeration(&state->hcd);
	verify(usb_hcd_begin_enumeration(NULL)==EINVAL,"a rejected enumeration does not leak a mutation reference");
	plan=device_handoff_prepare_timeout(1000);
	if(!verify(plan!=NULL,"capture a stable topology after all USB callbacks retire"))goto done;
	unsigned controls=state->controls;
	verify(usb_hcd_begin_enumeration(&state->hcd)==EBUSY&&!state->hcd.enumerators,"a reserved snapshot rejects enumeration before changing counters");
	discovered=NULL;
	verify(usb_enumerate_device(&state->hcd,NULL,2,USB_SPEED_FULL,&discovered)==EBUSY&&!discovered,"reserved topology cannot publish a new child");
	verify(usb_register_hcd(&spare->hcd)==EBUSY&&!spare->starts&&!spare->hcd.bus.registered,"HCD reservation fails before start callbacks");
	verify(usb_register_driver(&late)==EBUSY&&!late.registered,"driver registration fails before publication or probe");
	verify(usb_set_configuration(udev,2)==EBUSY&&state->configuration==1,"configuration remains unchanged during reservation");
	verify(usb_clear_halt(udev,0x01)==EBUSY&&state->controls==controls,"configuration refusal issues no control request");
	verify(usb_unregister_driver(&owner)==EBUSY&&owner.registered&&!disconnect_count,"driver removal invokes no callback during reservation");
	if(!verify(usb_unregister_device(udev)==EBUSY&&udev->registered,"device removal preserves publication during reservation"))goto done;
	if(!verify(usb_unregister_hcd(&state->hcd)==EBUSY&&state->hcd.bus.registered&&!state->stops,"host removal cannot stop a reserved controller"))goto done;
	verify(!device_handoff_destroy(plan),"cancel the device snapshot before resuming lifecycle operations");
	plan=NULL;
	verify(!usb_set_configuration(udev,2)&&!usb_set_configuration(udev,1),"configuration and actual class reprobe resume after cancellation");
	verify(probe_count==3&&disconnect_count==2&&udev->interfaces[0].driver==&owner,"the restored driver workers run on the same device after rollback");
done:
	if(plan)(void)device_handoff_destroy(plan);
	if(late.registered)verify(!usb_unregister_driver(&late),"remove a late fixture driver");
	if(owner.registered)verify(!usb_unregister_driver(&owner),"remove the ordinary fixture driver after rollback");
	if(state&&state->hcd.bus.registered)verify(!usb_unregister_hcd(&state->hcd),"remove the ordinary fixture host after rollback");
	if(spare&&spare->hcd.bus.registered)(void)usb_unregister_hcd(&spare->hcd);
	if(udev)usb_put_device(udev);
	free(spare);
	free(state);
	log_info("USB lifecycle handoff self test done: %u passed, %u failed",total_passed,total_failed);
	return total_failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(usb_lifecycle_handoff,"usb-lifecycle-handoff","USB callback lifetime and machine snapshot exclusion",selftest,SELFTEST_DEFAULT);
