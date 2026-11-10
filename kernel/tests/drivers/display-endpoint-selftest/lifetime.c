/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "display-endpoint-test"
#include<kernel/tests/selftest.h>
#include"display-endpoint-fixture.h"

typedef struct access_race{
	display_endpoint_fixture*fixture;
	display_endpoint*endpoint;
	completion entered;
	completion release;
	completion done;
	int result;
}access_race;

static int access_worker(void*data){
	access_race*race=data;
	display_access access;
	race->result=display_endpoint_access_begin(race->endpoint,&access);
	complete_all(&race->entered);
	if(!race->result){
		while(wait_for_completion(&race->release))task_yield();
		display_endpoint_access_end(&access);
	}
	complete_all(&race->done);
	return 0;
}

static int remove_worker(void*data){
	access_race*race=data;
	complete_all(&race->entered);
	race->result=display_device_unregister(&race->fixture->display);
	complete_all(&race->done);
	return 0;
}

static task*start_worker(const char*name,int(*entry)(void*),access_race*race){
	task*worker=task_create_kernel_ex(name,entry,race,TASK_PRIORITY_DEFAULT,false);
	if(!display_endpoint_test_check(worker!=NULL,"create a real display lifetime race thread"))return NULL;
	if(!display_endpoint_test_check(!task_start(worker),"start a real display lifetime race thread")){
		task_free(worker);
		return NULL;
	}
	return worker;
}

static bool join_worker(task*worker){
	if(!worker)return true;
	int code=-1;
	return display_endpoint_test_check(!task_join(worker,&code)&&!code,"join race worker before releasing its hardware or stack context");
}

void display_endpoint_test_lifetime(void){
	display_endpoint_fixture*fixture=display_endpoint_test_create("display-endpoint-race");
	display_endpoint_fixture*other=display_endpoint_test_create("display-endpoint-independent");
	display_endpoint*endpoint=fixture?display_endpoint_ref(fixture->display.endpoint):NULL;
	access_race access={.fixture=fixture,.endpoint=endpoint},removal={.fixture=fixture};
	task*reader=NULL,*remover=NULL;
	completion_init(&access.entered,"display-access-entered");
	completion_init(&access.release,"display-access-release");
	completion_init(&access.done,"display-access-done");
	completion_init(&removal.entered,"display-remove-entered");
	completion_init(&removal.done,"display-remove-done");
	if(!display_endpoint_test_check(fixture&&other&&endpoint,"register two independent displays for lifetime contention"))goto done;
	reader=start_worker("display-access-test",access_worker,&access);
	if(!reader)goto done;
	if(!display_endpoint_test_check(
		!selftest_wait_completion(&access.entered)&&!access.result,"reader owns its short hardware access before unregister"
	))goto done;
	area dirty={{0,0},{4,4}};
	display_endpoint_test_check(
		!display_endpoint_refresh(other->display.endpoint,&dirty)&&other->flush_calls==1,
		"an operation lock on one display does not serialize other display devices"
	);
	remover=start_worker("display-remove-test",remove_worker,&removal);
	if(!remover)goto done;
	if(!display_endpoint_test_check(!selftest_wait_completion(&removal.entered),"removal thread enters while hardware access is active"))goto done;
	display_endpoint_test_check(
		wait_for_completion_timeout(&removal.done,10)==ETIMEDOUT,
		"hardware teardown waits for the active short access without freeing screen storage"
	);
	display_endpoint_test_check(
		fixture->display.screen.buffer==fixture->pixels&&atomic_read(&fixture->display.screen_references)==1,
		"in-flight operation retains exactly one live screen while unregister is pending"
	);
	display_record record;
	display_endpoint_test_check(
		!display_endpoint_record_get(endpoint,&record)&&record.connected,"metadata remains independently readable during access/removal contention"
	);
	complete_all(&access.release);
	if(!join_worker(reader))return;
	reader=NULL;
	if(!join_worker(remover))return;
	remover=NULL;
	display_endpoint_test_check(
		!removal.result&&!fixture->display.registered&&!fixture->display.screen.buffer,
		"unregister completes after access drains and removes scanout storage"
	);
	display_access borrowed;
	display_endpoint_test_check(display_endpoint_access_begin(endpoint,&borrowed)==ENODEV,"retained endpoint cannot reacquire the drained and unplugged backend");
done:
	complete_all(&access.release);
	if(!join_worker(reader)||!join_worker(remover))return;
	display_endpoint_test_destroy(fixture);
	display_endpoint_test_destroy(other);
	display_endpoint_put(endpoint);
}
