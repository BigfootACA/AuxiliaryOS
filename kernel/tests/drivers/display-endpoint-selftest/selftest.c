/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "display-endpoint-test"
#include"display-endpoint-fixture.h"

static unsigned passed,failed;
static unsigned observer_calls;

bool display_endpoint_test_check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static void observed(uint64_t generation){
	(void)generation;
	__atomic_fetch_add(&observer_calls,1,__ATOMIC_RELAXED);
}

REGISTER_DISPLAY_OBSERVER(endpoint_test,observed);

static void inventory_test(void){
	size_t written=0,total=0;
	int r=display_inventory_snapshot(NULL,0,&written,&total);
	display_endpoint_test_check((r==0||r==ENOSPC)&&!written,"inventory sizing exposes only the required number of displays");
	size_t baseline=total;
	unsigned callbacks=__atomic_load_n(&observer_calls,__ATOMIC_RELAXED);
	uint64_t generation=display_inventory_generation();
	display_endpoint_fixture*fixture=display_endpoint_test_create("display-endpoint-identity");
	if(!display_endpoint_test_check(fixture!=NULL,"register an actual generic display for endpoint inventory"))return;
	display_endpoint*endpoint=display_endpoint_ref(fixture->display.endpoint);
	display_record record={0};
	uint64_t id=0;
	uint64_t attachment=0;
	if(!display_endpoint_test_check(
		endpoint&&!display_endpoint_record_get(endpoint,&record),"copy registered display identity without a device pointer"
	))goto done;
	id=record.id,attachment=record.attachment;
	display_endpoint_test_check(
		id&&record.connected&&record.mode_count==2&&record.current_mode==0&&record.mode_generation&&
		record.attachment&&record.output_generation&&record.role==DISPLAY_ENDPOINT_ROLE_UNKNOWN&&
		record.scanout==DISPLAY_ENDPOINT_SCANOUT_UNKNOWN&&
		!strcmp(record.device_id,"display-endpoint-identity")&&!strcmp(record.driver_id,"display-endpoint-test")&&
		!strcmp(record.connector_key,"of:/display-bus@2000/panel@1000")&&
		!strcmp(record.physical_path,"/display-bus@2000/panel@1000")&&
		!strcmp(record.bus_path,"/display-bus@2000")&&
		record.bus_address==0x300000&&record.bus_length==0x1000,
		"stable endpoint identity and mode geometry describe the actual registered device"
	);
	display_endpoint_test_check(
		display_inventory_generation()>generation&&__atomic_load_n(&observer_calls,__ATOMIC_RELAXED)>callbacks,
		"publication changes the independent inventory generation and notifies observers"
	);
	display_endpoint*pin=display_endpoint_get_by_id(id);
	display_endpoint_test_check(pin==endpoint,"stable ID lookup pins copied endpoint metadata");
	display_endpoint_put(pin);
	(void)display_inventory_snapshot(NULL,0,&written,&total);
	display_endpoint_test_check(total==baseline+1,"registering one display changes the inventory count once");
	display_record*records=calloc(total+1,sizeof(*records));
	if(display_endpoint_test_check(records!=NULL,"allocate an exact inventory snapshot with an output guard")){
		size_t capacity=total;
		memset(&records[capacity],0xa5,sizeof(*records));
		display_record guard=records[capacity];
		bool found=false;
		r=display_inventory_snapshot(records,capacity,&written,&total);
		for(size_t i=0;i<written;i++)if(records[i].id==id)found=records[i].connected;
		display_endpoint_test_check(
			!r&&found&&!memcmp(&records[capacity],&guard,sizeof(guard)),"full snapshot lists the real ID and never overwrites its guard"
		);
		free(records);
	}
	display_mode mode={0};
	display_endpoint_test_check(
		!display_endpoint_mode_get(endpoint,1,&mode)&&mode.width==2&&mode.height==2,"endpoint modes are copied complete declarations"
	);
	memset(&mode,0xa5,sizeof(mode));
	display_mode before=mode;
	display_endpoint_test_check(
		display_endpoint_mode_get(endpoint,2,&mode)==ERANGE&&!memcmp(&mode,&before,sizeof(mode)),"invalid mode leaves the destination unchanged"
	);
	display_endpoint_test_check(display_inventory_snapshot(NULL,1,&written,&total)==EINVAL,"null inventory buffer cannot claim nonzero capacity");
	display_endpoint_test_check(
		display_endpoint_record_get(NULL,&record)==EINVAL&&display_endpoint_mode_get(endpoint,0,NULL)==EINVAL,
		"metadata API rejects invalid objects and outputs"
	);
	strlcpy(fixture->dev.id,"mutated-device",sizeof(fixture->dev.id));
	fixture->resource.real=0x400000;
	display_endpoint_test_check(
		!display_endpoint_record_get(endpoint,&record)&&!strcmp(record.device_id,"display-endpoint-identity")&&
		record.bus_address==0x300000&&!strcmp(record.physical_path,"/display-bus@2000/panel@1000"),
		"published bus path and resource identity do not alias mutable device storage"
	);
	display_endpoint_test_check(
		!atomic_read(&fixture->display.screen_references),"long-lived endpoint metadata never owns a screen or hardware reference"
	);
	fixture->deny_remove=true;
	display_endpoint_test_check(
		display_device_unregister(&fixture->display)==EBUSY&&fixture->display.registered,"a refusing display client keeps unregister retryable"
	);
	display_access access;
	if(display_endpoint_test_check(!display_endpoint_access_begin(endpoint,&access),"failed removal restores short hardware access"))
		display_endpoint_access_end(&access);
	fixture->deny_remove=false;
	display_endpoint_test_check(!display_device_unregister(&fixture->display),"retained endpoint refs do not block hardware unregister");
	display_endpoint_test_check(
		!display_endpoint_record_get(endpoint,&record)&&!record.connected&&record.id==id,
		"unplugged metadata retains identity but clears hardware connectivity"
	);
	display_endpoint_test_check(!display_endpoint_get_by_id(id),"unplugged hardware leaves the live ID registry");
	display_endpoint_test_check(
		display_endpoint_access_begin(endpoint,&access)==ENODEV&&!access.endpoint&&!access.screen,
		"unplugged endpoint cannot acquire stale hardware or screen storage"
	);
	memzero(fixture->modes,sizeof(fixture->modes));
	display_endpoint_test_destroy(fixture);
	fixture=NULL;
	display_endpoint_test_check(
		!display_endpoint_mode_get(endpoint,1,&mode)&&mode.width==2&&mode.height==2,
		"copied mode metadata remains valid after backend memory is destroyed"
	);
	(void)display_inventory_snapshot(NULL,0,&written,&total);
	display_endpoint_test_check(total==baseline,"unregister restores the real inventory count without leaking an endpoint");
	fixture=display_endpoint_test_create("display-endpoint-identity");
	if(display_endpoint_test_check(fixture!=NULL,"reregister a backend with the same hardware identity")){
		(void)display_endpoint_record_get(fixture->display.endpoint,&record);
		display_endpoint_test_check(record.id>id&&record.attachment>attachment&&
			record.output_generation==1,"reused hardware identity gets new endpoint and attachment generations");
	}
	display_endpoint_test_destroy(fixture);
	fixture=display_endpoint_test_create_identity("display-endpoint-identity-key",
		"test:panel-1",DISPLAY_ENDPOINT_ROLE_INTERNAL,DISPLAY_ENDPOINT_SCANOUT_INDEPENDENT);
	if(display_endpoint_test_check(fixture!=NULL,"publish driver-supplied connector identity")){
		(void)display_endpoint_record_get(fixture->display.endpoint,&record);
		display_endpoint_test_check(!strcmp(record.connector_key,"test:panel-1")&&
			record.role==DISPLAY_ENDPOINT_ROLE_INTERNAL&&
			record.scanout==DISPLAY_ENDPOINT_SCANOUT_INDEPENDENT,
			"connector key, endpoint role and independent scanout survive publication");
	}
done:
	display_endpoint_test_destroy(fixture);
	display_endpoint_put(endpoint);
}

static void operations_test(void){
	display_endpoint_fixture*fixture=display_endpoint_test_create("display-endpoint-modes");
	if(!display_endpoint_test_check(fixture!=NULL,"register real mode and flush callbacks"))return;
	display_endpoint*endpoint=display_endpoint_ref(fixture->display.endpoint);
	display_record before={0},after={0};
	display_access access;
	(void)display_endpoint_record_get(endpoint,&before);
	if(display_endpoint_test_check(!display_endpoint_access_begin(endpoint,&access),"begin short access to the actual logical screen")){
		display_endpoint_test_check(
			access.device==&fixture->dev&&access.screen==&fixture->display.screen&&atomic_read(&fixture->display.screen_references)==1,
			"only the active operation holds a real screen reference"
		);
		display_endpoint_access_end(&access);
		display_endpoint_test_check(
			!access.endpoint&&!access.device&&!access.screen&&!atomic_read(&fixture->display.screen_references),
			"ending access releases and clears every borrowed pointer"
		);
		display_endpoint_access_end(&access);
	}
	display_endpoint_test_check(!display_endpoint_mode_set(endpoint,1)&&fixture->mode_calls==1,"mode transaction reaches the real hardware callback");
	(void)display_endpoint_record_get(endpoint,&after);
	display_endpoint_test_check(
		after.current_mode==1&&after.mode_generation>before.mode_generation&&after.generation>before.generation&&
		after.output_generation>before.output_generation,
		"successful mode changes update copied current mode and inventory generation"
	);
	display_endpoint_test_check(after.attachment&&after.attachment==before.attachment,
		"a mode change keeps the attachment of the registration");
	fixture->fail_mode=true;
	display_endpoint_test_check(display_endpoint_mode_set(endpoint,0)==EIO,"hardware mode failure propagates without a fabricated success");
	(void)display_endpoint_record_get(endpoint,&before);
	display_endpoint_test_check(
		before.current_mode==after.current_mode&&before.mode_generation==after.mode_generation&&
		before.output_generation==after.output_generation,
		"failed mode transaction leaves copied current geometry unchanged"
	);
	fixture->fail_mode=false;
	display_endpoint_test_check(display_endpoint_mode_set(endpoint,2)==ERANGE&&fixture->mode_calls==2,"unsupported mode cannot reach hardware callback");
	area dirty={{0,0},{2,2}};
	display_endpoint_test_check(!display_endpoint_refresh(endpoint,&dirty)&&fixture->flush_calls==1,"endpoint refresh invokes actual scanout flush semantics");
	display_endpoint_test_check(!memcmp(&fixture->flushed,&dirty,sizeof(dirty)),"flush receives the actual clipped dirty rectangle");
	display_endpoint_test_check(display_endpoint_refresh(endpoint,NULL)==EINVAL,"missing dirty rectangle cannot begin a flush");
	display_layer*layer=NULL;
	if(display_endpoint_test_check(
		!display_layer_create(&fixture->dev,&layer,DISPLAY_LAYER_ID_AUTO,fixture->pixels,
			sizeof(fixture->pixels),4,4,16,FORMAT_BGRA8888),
		"create a layer whose screen can be borrowed independently"
	)){
		screen*first=display_layer_get_screen(layer);
		screen*second=display_layer_get_screen(layer);
		if(display_endpoint_test_check(
			first&&second&&atomic_read(&fixture->display.screen_references)==2,
			"two clients can borrow a layer screen independently"
		)){
			display_endpoint_test_check(
				!display_layer_destroy(layer)&&display_layer_count(&fixture->dev)==0&&
					first->buffer==fixture->pixels&&second->buffer==fixture->pixels,
				"layer teardown completes while borrowed screen storage remains live"
			);
			display_put_screen(first);
			display_endpoint_test_check(
				second->buffer==fixture->pixels&&atomic_read(&fixture->display.screen_references)==1,
				"a cancelled client's reference cannot free a screen another client still uses"
			);
			display_put_screen(second);
			display_endpoint_test_check(
				!atomic_read(&fixture->display.screen_references),
				"the last returned screen reference frees the torn-down layer"
			);
		}else{
			display_put_screen(first);
			display_put_screen(second);
			(void)display_layer_destroy(layer);
		}
	}
	display_endpoint_test_check(
		display_endpoint_access_begin(NULL,&access)==EINVAL&&display_endpoint_access_begin(endpoint,NULL)==EINVAL,
		"short-access contract rejects invalid endpoints and output leases"
	);
	(void)display_endpoint_record_get(endpoint,&before);
	uint64_t inventory_generation=display_inventory_generation();
	display_endpoint_test_check(!display_endpoint_invalidate(endpoint),
		"endpoint invalidation succeeds before device unregister");
	display_endpoint_test_check(
		display_endpoint_access_begin(endpoint,&access)==ENODEV&&
		display_endpoint_record_get(endpoint,&after)==0&&!after.connected&&
		after.output_generation>before.output_generation&&
		display_inventory_generation()>inventory_generation,
		"invalidated endpoint rejects new hardware access and advances its output generation"
	);
	display_endpoint_test_destroy(fixture);
	display_endpoint_test_check(
		display_endpoint_mode_set(endpoint,0)==ENODEV&&display_endpoint_refresh(endpoint,&dirty)==ENODEV,
		"removed hardware rejects mode and flush operations through retained endpoint metadata"
	);
	display_endpoint_put(endpoint);
}

static int endpoint_selftest(void){
	passed=failed=0;
	inventory_test();
	operations_test();
	display_endpoint_test_lifetime();
	display_endpoint_test_edid();
	display_endpoint_test_bridge_edid();
	display_endpoint_test_qcom_dp_edid();
	log_info("display endpoint self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(display_endpoint,"display-endpoint","Retained display inventory and short hardware access",endpoint_selftest,0);
