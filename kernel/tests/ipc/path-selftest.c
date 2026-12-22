#include"../../ipc/ipcbus/ipcbus-private.h"
#include<kernel/tests/selftest.h>
#include<kernel/task/sync.h>
#include<kernel/task/task-api.h>
#include<kernel/task/syscall.h>
#include<sys/mman.h>

static unsigned passed,failed;

static bool check(bool good,const char*name){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",name);}
	return good;
}

static int path_test_value(int64_t number,ipcbus_pvalue**out){
	ipcbus_writer writer;
	ipcbus_src src;
	ipcbus_sender who={0};
	const void*data=NULL;
	size_t len=0;
	int r;
	*out=NULL;
	ipcbus_writer_init(&writer,NULL,0);
	r=ipcbus_write_int(&writer,number);
	if(!r)r=ipcbus_writer_finish(&writer,&data,&len);
	if(!r){
		src=(ipcbus_src){.kptr=data,.len=len};
		r=ipcbus_pvalue_new(&src,&who,out);
	}
	ipcbus_writer_fini(&writer);
	return r;
}

typedef struct path_shutdown_watch{
	ipcbus_kwatch*watch;
	ipcbus_kchannel*publication;
	completion entered;
	uint64_t bus;
	int create_result;
}path_shutdown_watch;

static void path_shutdown_watch_gone(uint64_t bus,void*priv){
	path_shutdown_watch*state=priv;
	state->bus=bus;
	complete(&state->entered);
	state->create_result=ipcbus_kchannel_create(
		"/system/test-path-watch-callback","Created",&state->publication);
}

typedef struct path_release_race{
	ipcbus_conn*manager;
	ipcbus_conn*owner;
	ipcbus_conn*sibling;
	const char*path;
	uint64_t generation;
	ipcbus_property*property;
	int create_result;
	int reserve_result,reserve_other_result;
	int bind_result,bind_manager_result,bind_generation_result;
	int release_manager_result,release_unit_result,release_generation_result;
	int claim_result,claim_role_result,claim_unit_result,claim_sibling_result;
}path_release_race;

static path_release_race*release_race_state;
static ipcbus_property*path_read_remove_property;
static unsigned path_read_remove_calls;

static int path_read_reset(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	(void)w;
	(void)read;
	(void)priv;
	return ECONNRESET;
}

static void path_read_remove_closed_entry(ipcbus_entry*entry,ipcbus_property*prop){
	(void)entry;
	if(prop!=path_read_remove_property)return;
	path_read_remove_calls++;
	path_read_remove_property=NULL;
	ipcbus_property_destroy(prop);
}

static void path_revoke_pause(void){
	path_release_race*r=release_race_state;
	task*caller=task_current();
	uint8_t role=caller->aux_role;
	char unit[sizeof(caller->aux_role_unit)];
	ipcbus_pvalue*value=NULL;
	uint64_t generation=0;
	if(!r)return;
	strlcpy(unit,caller->aux_role_unit,sizeof(unit));
	caller->aux_role=AUX_ROLE_MANAGER;
	r->reserve_result=ipcbus_path_reserve(r->manager,r->path,"path-test",&generation);
	r->reserve_other_result=ipcbus_path_reserve(r->sibling,r->path,"other",&generation);
	r->bind_result=ipcbus_path_bind(r->manager,r->sibling,r->path,r->owner->id,r->generation);
	r->bind_manager_result=ipcbus_path_bind(r->sibling,r->owner,r->path,r->owner->id,r->generation);
	r->bind_generation_result=ipcbus_path_bind(r->manager,r->sibling,r->path,r->owner->id,r->generation+1);
	r->release_manager_result=ipcbus_path_release(r->sibling,r->path,"path-test",r->generation);
	r->release_unit_result=ipcbus_path_release(r->manager,r->path,"other",r->generation);
	r->release_generation_result=ipcbus_path_release(r->manager,r->path,"path-test",r->generation+1);
	caller->aux_role=AUX_ROLE_SERVICE;
	strlcpy(caller->aux_role_unit,"path-test",sizeof(caller->aux_role_unit));
	r->claim_result=ipcbus_path_claim(r->owner,r->path);
	r->create_result=path_test_value(3,&value);
	if(!r->create_result){
		r->create_result=ipcbus_property_create(r->owner,NULL,r->path,"ReleaseRace",
			0,0,IPCBUS_MODE_DEFAULT,value,NULL,NULL,&r->property);
		value=NULL;
	}
	ipcbus_pvalue_put(value);
	caller->aux_role=AUX_ROLE_MANAGER;
	strlcpy(caller->aux_role_unit,"path-test",sizeof(caller->aux_role_unit));
	r->claim_role_result=ipcbus_path_claim(r->owner,r->path);
	caller->aux_role=AUX_ROLE_SERVICE;
	strlcpy(caller->aux_role_unit,"other",sizeof(caller->aux_role_unit));
	r->claim_unit_result=ipcbus_path_claim(r->owner,r->path);
	strlcpy(caller->aux_role_unit,"path-test",sizeof(caller->aux_role_unit));
	r->claim_sibling_result=ipcbus_path_claim(r->sibling,r->path);
	caller->aux_role=role;
	strlcpy(caller->aux_role_unit,unit,sizeof(caller->aux_role_unit));
}

typedef struct path_close_wait{
	ipcbus_conn*lease;
	completion entered;
	completion done;
}path_close_wait;

typedef struct path_free_race_gate{
	completion first_entered;
	completion allow_first;
	volatile unsigned hook_calls;
}path_free_race_gate;

typedef struct path_release_worker{
	ipcbus_conn*manager;
	const char*path;
	const char*unit;
	uint64_t generation;
	completion started;
	completion* done;
	int result;
}path_release_worker;

typedef struct path_shutdown_worker{
	ipcbus_conn*manager;
	completion started;
	completion done;
}path_shutdown_worker;

static path_free_race_gate*free_race_gate;

static void path_free_race_pause(void){
	path_free_race_gate*gate=free_race_gate;
	unsigned call;
	if(!gate)return;
	call=__atomic_add_fetch(&gate->hook_calls,1,__ATOMIC_ACQ_REL);
	if(call==1){
		complete(&gate->first_entered);
		(void)wait_for_completion_timeout(&gate->allow_first,
			selftest_wait_budget());
		return;
	}
	/*
	 * A mutation without the revoking check reaches free_reservation twice.
	 * Stop the second worker before it can free the shared reservation; the
	 * assertion below still records that it was admitted to the teardown.
	 */
	task_exit(0);
}

static int run_path_release_worker(void*data){
	path_release_worker*worker=data;
	task*caller=task_current();
	uint8_t role=caller->aux_role;
	caller->aux_role=AUX_ROLE_MANAGER;
	complete(&worker->started);
	worker->result=ipcbus_path_release(worker->manager,worker->path,
		worker->unit,worker->generation);
	caller->aux_role=role;
	if(worker->done)complete(worker->done);
	return 0;
}

static int run_path_shutdown_worker(void*data){
	path_shutdown_worker*worker=data;
	complete(&worker->started);
	ipcbus_conn_shutdown(worker->manager);
	complete(&worker->done);
	return 0;
}

static task*start_path_worker(const char*name,runnable_t*entry,void*data){
	task*worker=task_create_kernel_ex(name,entry,data,TASK_PRIORITY_DEFAULT,false);
	if(!worker)return NULL;
	if(task_start(worker)){
		task_free(worker);
		return NULL;
	}
	return worker;
}

static bool path_bound_generation(const char*path,uint64_t*generation){
	ipcbus_entry*entry=NULL;
	bool found=false;
	if(ipcbus_entry_get(IPCBUS_KIND_PATH,path,"",false,&entry))return false;
	spinlock_lock(&ipcbus_ns_lock);
	if(entry->security){
		*generation=entry->security->generation;
		found=true;
	}
	spinlock_unlock(&ipcbus_ns_lock);
	ipcbus_entry_put(entry);
	return found;
}

static bool path_security_balanced(ipcbus_conn*manager,ipcbus_conn*owner,
	ipcbus_conn*lease,const char*path,size_t reservations){
	ipcbus_entry*entry=NULL;
	bool balanced=false;
	bool has_security=false;
	size_t reservation_count=0;
	int manager_refs=0,owner_refs=0,lease_refs=0;
	int entry_result=ipcbus_entry_get(IPCBUS_KIND_PATH,path,"",false,&entry);
	if(entry_result&&entry_result!=ENOENT)return false;
	spinlock_lock(&ipcbus_ns_lock);
	has_security=!entry_result&&entry->security!=NULL;
	reservation_count=manager->reservations.count;
	manager_refs=manager->refs;
	owner_refs=owner->refs;
	lease_refs=lease->refs;
	balanced=!has_security&&reservation_count==reservations&&manager_refs==1&&
		owner_refs==1&&lease_refs==1;
	spinlock_unlock(&ipcbus_ns_lock);
	if(!entry_result)ipcbus_entry_put(entry);
	return balanced;
}

static void path_parallel_release_case(ipcbus_conn*manager,ipcbus_conn*owner,
	ipcbus_conn*lease,const char*path){
	uint64_t generation=0;
	path_free_race_gate gate={
		.first_entered=completion_initiator("ipcbus-release-first-entered"),
		.allow_first=completion_initiator("ipcbus-release-first-allow"),
	};
	path_release_worker workers[2]={
		{.manager=manager,.path=path,.unit="path-test",.result=EINTR,
			.started=completion_initiator("ipcbus-release-a-started")},
		{.manager=manager,.path=path,.unit="path-test",.result=EINTR,
			.started=completion_initiator("ipcbus-release-b-started")},
	};
	task*first=NULL,*second=NULL;
	bool first_entered=false;
	check(!ipcbus_path_reserve(manager,path,"path-test",&generation),
		"reserve the parallel release path");
	check(!ipcbus_path_bind(manager,owner,path,lease->id,generation),
		"bind the parallel release path");
	check(path_bound_generation(path,&generation),"read the parallel release generation");
	workers[0].generation=generation;
	workers[1].generation=generation;
	free_race_gate=&gate;
	ipcbus_path_revoke_test_hook=path_free_race_pause;
	first=start_path_worker("ipcbus-release-a",run_path_release_worker,&workers[0]);
	check(first&&!selftest_wait_completion(&workers[0].started),
		"start first parallel release worker");
	if(first)first_entered=!selftest_wait_completion(&gate.first_entered);
	check(first_entered,"first release enters teardown");
	if(first_entered){
		second=start_path_worker("ipcbus-release-b",run_path_release_worker,&workers[1]);
		check(second&&!selftest_wait_completion(&workers[1].started),
			"start second parallel release worker");
		if(second)selftest_task_join(second,NULL);
	}
	complete(&gate.allow_first);
	if(first)selftest_task_join(first,NULL);
	ipcbus_path_revoke_test_hook=NULL;
	free_race_gate=NULL;
	check(__atomic_load_n(&gate.hook_calls,__ATOMIC_ACQUIRE)==1&&
		workers[0].result==0&&workers[1].result==ECONNRESET,
		"parallel release has one teardown owner");
	check(path_security_balanced(manager,owner,lease,path,0),
		"parallel release leaves refs and security balanced");
	ipcbus_conn_shutdown(lease);
}

static void path_release_shutdown_case(ipcbus_conn*manager,ipcbus_conn*owner,
	ipcbus_conn*lease,const char*path){
	uint64_t generation=0;
	path_free_race_gate gate={
		.first_entered=completion_initiator("ipcbus-shutdown-first-entered"),
		.allow_first=completion_initiator("ipcbus-shutdown-first-allow"),
	};
	path_release_worker release={.manager=manager,.path=path,.unit="path-test",
		.result=EINTR,.started=completion_initiator("ipcbus-shutdown-release-started")};
	path_shutdown_worker shutdown={.manager=manager,
		.started=completion_initiator("ipcbus-shutdown-manager-started"),
		.done=completion_initiator("ipcbus-shutdown-manager-done")};
	task*shutdown_task=NULL,*release_task=NULL;
	bool first_entered=false;
	check(!ipcbus_path_reserve(manager,path,"path-test",&generation),
		"reserve the manager shutdown race path");
	check(!ipcbus_path_bind(manager,owner,path,lease->id,generation),
		"bind the manager shutdown race path");
	check(path_bound_generation(path,&generation),"read the manager shutdown generation");
	release.generation=generation;
	free_race_gate=&gate;
	ipcbus_path_revoke_test_hook=path_free_race_pause;
	shutdown_task=start_path_worker("ipcbus-manager-shutdown",
		run_path_shutdown_worker,&shutdown);
	check(shutdown_task&&!selftest_wait_completion(&shutdown.started),
		"start manager shutdown worker");
	if(shutdown_task)first_entered=!selftest_wait_completion(&gate.first_entered);
	check(first_entered,"manager shutdown enters teardown");
	if(first_entered){
		release_task=start_path_worker("ipcbus-shutdown-release",
			run_path_release_worker,&release);
		check(release_task&&!selftest_wait_completion(&release.started),
			"start release during manager shutdown");
		if(release_task)selftest_task_join(release_task,NULL);
	}
	complete(&gate.allow_first);
	if(shutdown_task)selftest_task_join(shutdown_task,NULL);
	ipcbus_path_revoke_test_hook=NULL;
	free_race_gate=NULL;
	check(__atomic_load_n(&gate.hook_calls,__ATOMIC_ACQUIRE)==1&&
		release.result==ECONNRESET&&manager->closed,
		"release versus manager shutdown has one teardown owner");
	check(path_security_balanced(manager,owner,lease,path,0),
		"manager shutdown leaves refs and security balanced");
	ipcbus_conn_shutdown(lease);
}

static int path_close_worker(void*data){
	path_close_wait*wait=data;
	complete(&wait->entered);
	ipcbus_conn_shutdown(wait->lease);
	complete(&wait->done);
	return 0;
}

static int path_property_review(ipcbus_kproperty*prop,ipcbus_view value,
	const ipcbus_sender*sender,void*priv){
	unsigned*calls=priv;
	(void)prop;
	(void)value;
	(void)sender;
	(*calls)++;
	return 0;
}

static int path_property_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	(void)read;
	(void)priv;
	return ipcbus_write_int(w,7);
}

typedef struct path_refresh_close{
	ipcbus_conn*owner;
	unsigned calls;
}path_refresh_close;

static void path_refresh_close_wait(int error,void*data){
	path_refresh_close*state=data;
	if(error||state->calls++)return;
	ipcbus_conn_shutdown(state->owner);
}

static int path_property_new(ipcbus_conn*owner,const char*path,const char*name,
	uint32_t flags,uint32_t mode,int64_t number,ipcbus_kproperty_review_fn review,
	void*priv,ipcbus_property**out){
	ipcbus_pvalue*value=NULL;
	int r=path_test_value(number,&value);
	if(!r)r=ipcbus_property_create(owner,NULL,path,name,0,flags,mode,value,review,priv,out);
	else ipcbus_pvalue_put(value);
	return r;
}

static void path_property_closed_case(void){
	const char*path="/system/test-path-property-closed";
	task*caller=task_current();
	int error=0;
	int32_t status=0;
	uint64_t version=0;
	ipcbus_conn*owner=ipcbus_conn_new(0,true,&error);
	ipcbus_property*refresh_prop=NULL,*many_prop=NULL,*reviewed_prop=NULL,*readonly_prop=NULL;
	ipcbus_property*found_prop=NULL;
	ipcbus_pvalue*found_value=NULL,*value=NULL;
	path_refresh_close refresh={.owner=owner};
	unsigned reviews=0;
	perm_cred denied={.uid=caller->euid+1,.gid=caller->egid+1};
	if(!check(owner!=NULL,"create property closed test owner"))return;
	if(!check(!path_property_new(owner,path,"RefreshClose",0,0600,1,NULL,NULL,&refresh_prop),
		"create refresh-close property"))refresh_prop=NULL;
	check(!path_property_new(owner,path,"ManyClosed",0,0600,1,NULL,NULL,&many_prop),
		"create closed multi-write property");
	check(!path_property_new(owner,path,"ReviewedClosed",IPCBUS_PROP_REVIEW,0600,1,
		path_property_review,&reviews,&reviewed_prop),"create closed reviewed property");
	check(!path_property_new(owner,path,"ReadonlyClosed",IPCBUS_PROP_READONLY,0444,1,
		NULL,NULL,&readonly_prop),"create closed read-only property");
	if(refresh_prop){
		refresh_prop->read=path_property_read;
		refresh_prop->read_priv=NULL;
		refresh_prop->value_ready=false;
		refresh_prop->test_read_wait=path_refresh_close_wait;
		refresh_prop->test_read_data=&refresh;
		int lookup=ipcbus_property_lookup_read(path,"RefreshClose",NULL,0,NULL,
			&found_prop,&found_value);
		check(lookup==ECONNRESET&&!found_prop&&!found_value&&refresh.calls==1,
			"a lookup observes the owner closing during refresh");
		if(found_prop)ipcbus_property_put(found_prop);
		if(found_value)ipcbus_pvalue_put(found_value);
	}
	ipcbus_conn_shutdown(owner);
	if(many_prop){
		int result=EIO;
		if(!path_test_value(2,&value))
			result=ipcbus_property_write_many(&many_prop,&value,1,true,NULL);
		else ipcbus_pvalue_put(value);
		value=NULL;
		check(result==ECONNRESET,"closing an owner rejects multi-write");
	}
	if(reviewed_prop){
		int result=EIO;
		if(!path_test_value(2,&value))
			result=ipcbus_property_write(reviewed_prop,value,false,NULL,NULL,0,&status,&version);
		else ipcbus_pvalue_put(value);
		value=NULL;
		check(result==ECONNRESET&&!reviews,
			"closing an owner rejects a non-owner write without review");
		result=EIO;
		status=0;
		if(!path_test_value(3,&value))
			result=ipcbus_property_write(reviewed_prop,value,false,&denied,NULL,0,&status,&version);
		else ipcbus_pvalue_put(value);
		value=NULL;
		check(result==EACCES&&!reviews,
			"non-owner write checks permission before the closed owner");
	}
	if(readonly_prop){
		int result=EIO;
		if(!path_test_value(4,&value))
			result=ipcbus_property_write(readonly_prop,value,false,NULL,NULL,0,&status,&version);
		else ipcbus_pvalue_put(value);
		value=NULL;
		check(result==EACCES,"non-owner write checks read-only before the closed owner");
	}
	ipcbus_property_destroy(refresh_prop);
	ipcbus_property_destroy(many_prop);
	ipcbus_property_destroy(reviewed_prop);
	ipcbus_property_destroy(readonly_prop);
	ipcbus_conn_shutdown(owner);
	ipcbus_conn_put(owner);
}

typedef struct path_disconnect_race{
	ipcbus_conn*owner;
	completion entered;
	completion resume;
	bool armed;
}path_disconnect_race;

static path_disconnect_race*disconnect_race_state;

static void path_disconnect_race_pause(ipcbus_conn*connection){
	path_disconnect_race*r=disconnect_race_state;
	if(!r||!r->armed||connection!=r->owner)return;
	r->armed=false;
	complete(&r->entered);
	(void)wait_for_completion_timeout(&r->resume,selftest_wait_budget());
}

static void path_race_watch_gone(uint64_t bus,void*priv){
	path_shutdown_watch*state=priv;
	state->bus=bus;
	complete(&state->entered);
	state->create_result=ipcbus_kchannel_create(
		"/system/test-path-anchor-race-pub","Created",&state->publication);
}

static void path_disconnect_race_case(void){
	const char*path_a="/system/test-path-anchor-race-a";
	const char*path_b="/system/test-path-anchor-race-b";
	task*caller=task_current();
	uint8_t original=caller->aux_role;
	char original_unit[sizeof(caller->aux_role_unit)];
	int error=0;
	uint64_t generation_a=0,generation_b=0;
	int wait_result=EINVAL;
	bool only_lease=false;
	ipcbus_conn*manager=ipcbus_conn_new(0,true,&error);
	ipcbus_conn*owner=ipcbus_conn_new(0,true,&error);
	ipcbus_conn*owner_lease=ipcbus_conn_new(0,true,&error);
	ipcbus_conn*next_owner=ipcbus_conn_new(0,true,&error);
	path_shutdown_watch watch={.entered=completion_initiator("ipcbus-anchor-race-watch")};
	path_close_wait close_wait={
		.lease=owner,
		.entered=completion_initiator("ipcbus-anchor-race-worker-started"),
		.done=completion_initiator("ipcbus-anchor-race-worker-done"),
	};
	path_disconnect_race race={
		.owner=owner,
		.entered=completion_initiator("ipcbus-anchor-race-entered"),
		.resume=completion_initiator("ipcbus-anchor-race-resume"),
		.armed=true,
	};
	task*worker=NULL;
	strlcpy(original_unit,caller->aux_role_unit,sizeof(original_unit));
	if(!check(manager&&owner&&owner_lease&&next_owner,"create anchor removal race connections"))goto out;
	caller->aux_role=AUX_ROLE_MANAGER;
	if(!check(!ipcbus_path_reserve(manager,path_a,"path-test",&generation_a),
		"reserve anchor removal race owner path"))goto out;
	if(!check(!ipcbus_path_bind(manager,owner,path_a,owner_lease->id,generation_a),
		"bind anchor removal race owner path"))goto out;
	if(!check(!ipcbus_path_reserve(manager,path_b,"path-test",&generation_b),
		"reserve anchor removal race lease path"))goto out;
	if(!check(!ipcbus_path_bind(manager,next_owner,path_b,owner->id,generation_b),
		"bind anchor removal race lease path"))goto out;
	if(!check(path_bound_generation(path_a,&generation_a),
		"read anchor removal race generation"))goto out;
	ipcbus_kcall watch_call={.caller=next_owner};
	if(!check(!ipcbus_kcall_watch_bus(&watch_call,path_race_watch_gone,&watch,&watch.watch),
		"watch anchor removal race owner shutdown"))goto out;
	disconnect_race_state=&race;
	ipcbus_path_disconnect_test_hook=path_disconnect_race_pause;
	worker=start_path_worker("ipcbus-anchor-race",path_close_worker,&close_wait);
	if(!check(worker!=NULL,"start anchor removal race closer"))goto out;
	if(!check(!selftest_wait_completion(&race.entered),
		"disconnect reaches the anchor removal window"))goto out;
	caller->aux_role=AUX_ROLE_MANAGER;
	if(!check(!ipcbus_path_release(manager,path_a,"path-test",generation_a),
		"another thread removes the owner anchor"))goto out;
	spinlock_lock(&ipcbus_ns_lock);
	only_lease=!owner->anchors.head&&owner->leases.head;
	spinlock_unlock(&ipcbus_ns_lock);
	check(only_lease,"owner anchors were removed leaving only leases");
	(void)mutex_lock_uninterruptible(&ipcbus_publication_lock);
	complete(&race.resume);
	wait_result=wait_for_completion_timeout(&watch.entered,1000);
	mutex_unlock(&ipcbus_publication_lock);
	if(wait_result!=0)selftest_wait_completion(&watch.entered);
	selftest_task_join(worker,NULL);
	worker=NULL;
	check(wait_result==ETIMEDOUT&&next_owner->closed&&!owner->leases.head,
		"lease-side revoke waits for publication lock after anchor removal");
out:
	complete(&race.resume);
	if(worker)selftest_task_join(worker,NULL);
	ipcbus_path_disconnect_test_hook=NULL;
	disconnect_race_state=NULL;
	if(watch.publication)ipcbus_kchannel_destroy(watch.publication);
	if(watch.watch)ipcbus_kwatch_cancel(watch.watch);
	caller->aux_role=AUX_ROLE_MANAGER;
	if(manager){
		if(path_bound_generation(path_b,&generation_b))
			(void)ipcbus_path_release(manager,path_b,"path-test",generation_b);
		ipcbus_conn_shutdown(manager);
	}
	if(next_owner)ipcbus_conn_shutdown(next_owner);
	if(owner_lease)ipcbus_conn_shutdown(owner_lease);
	if(owner)ipcbus_conn_shutdown(owner);
	if(next_owner)ipcbus_conn_put(next_owner);
	if(owner_lease)ipcbus_conn_put(owner_lease);
	if(owner)ipcbus_conn_put(owner);
	if(manager)ipcbus_conn_put(manager);
	caller->aux_role=original;
	strlcpy(caller->aux_role_unit,original_unit,sizeof(caller->aux_role_unit));
}

static void path_publication_lock_case(void){
	const char*release_path="/system/test-path-lock-release";
	const char*disconnect_path="/system/test-path-lock-disconnect";
	task*caller=task_current();
	uint8_t original=caller->aux_role;
	int error=0;
	uint64_t generation=0;
	ipcbus_conn*release_manager=ipcbus_conn_new(0,true,&error);
	ipcbus_conn*disconnect_manager=ipcbus_conn_new(0,true,&error);
	completion release_done=completion_initiator("ipcbus-release-lock-done");
	path_release_worker release={
		.manager=release_manager,
		.path=release_path,
		.unit="path-test",
		.started=completion_initiator("ipcbus-release-lock-started"),
		.done=&release_done,
		.result=EINTR,
	};
	path_close_wait close={
		.lease=disconnect_manager,
		.entered=completion_initiator("ipcbus-disconnect-lock-entered"),
		.done=completion_initiator("ipcbus-disconnect-lock-done"),
	};
	task*worker=NULL;
	int wait_result=EINVAL;
	if(!check(release_manager&&disconnect_manager,
		"create publication lock test managers"))goto out;
	caller->aux_role=AUX_ROLE_MANAGER;
	if(check(!ipcbus_path_reserve(release_manager,release_path,
		"path-test",&generation),"reserve path for release lock test")){
		release.generation=generation;
		(void)mutex_lock_uninterruptible(&ipcbus_publication_lock);
		worker=start_path_worker("ipcbus-release-lock",
			run_path_release_worker,&release);
		if(check(worker!=NULL,"start publication lock release worker")){
			check(!selftest_wait_completion(&release.started),
				"publication lock release worker starts");
			wait_result=wait_for_completion_timeout(&release_done,1000);
		}
		mutex_unlock(&ipcbus_publication_lock);
		if(worker){
			if(wait_result!=0)selftest_wait_completion(&release_done);
			selftest_task_join(worker,NULL);
			worker=NULL;
		}
		check(wait_result==ETIMEDOUT&&release.result==0&&
			!path_bound_generation(release_path,&generation),
			"path release waits for the publication lock");
	}
	wait_result=EINVAL;
	if(check(!ipcbus_path_reserve(disconnect_manager,disconnect_path,
		"path-test",&generation),"reserve path for disconnect lock test")){
		(void)mutex_lock_uninterruptible(&ipcbus_publication_lock);
		worker=start_path_worker("ipcbus-disconnect-lock",
			path_close_worker,&close);
		if(check(worker!=NULL,"start publication lock disconnect worker")){
			check(!selftest_wait_completion(&close.entered),
				"publication lock disconnect worker starts");
			wait_result=wait_for_completion_timeout(&close.done,1000);
		}
		mutex_unlock(&ipcbus_publication_lock);
		if(worker){
			if(wait_result!=0)selftest_wait_completion(&close.done);
			selftest_task_join(worker,NULL);
			worker=NULL;
		}
		check(wait_result==ETIMEDOUT&&disconnect_manager->closed&&
			!path_bound_generation(disconnect_path,&generation),
			"manager disconnect waits for the publication lock");
	}
out:
	if(worker)selftest_task_join(worker,NULL);
	if(release_manager){
		ipcbus_conn_shutdown(release_manager);
		ipcbus_conn_put(release_manager);
	}
	if(disconnect_manager){
		ipcbus_conn_shutdown(disconnect_manager);
		ipcbus_conn_put(disconnect_manager);
	}
	caller->aux_role=original;
}

static void pending_property_ref_test(ipcbus_conn*manager){
	const char*path="/system/test-path-lease-ref";
	const char*name="PendingRef";
	const uintn_t base=0x53000000;
	task*caller=task_current();
	mm_struct*saved_mm=caller->mm,*mm=mm_new();
	fd_table*saved_files=caller->files,*files=fdtable_new();
	ipcbus_conn*pending=NULL;
	ipcbus_property*property=NULL;
	file*bus_file=NULL,*property_file=NULL;
	uint64_t generation=0;
	int busfd=-1,propertyfd=-1,error=0,r;
	unsigned alive=ipcbus_alive_properties;
	bool borrowed=false;
	ipcbus_src src={.kptr="",.len=0};
	ipcbus_sender who={0};
	ipcbus_pvalue*value=NULL;
	if(!mm||!files||!(pending=ipcbus_conn_new(0,true,&error))){
		check(false,"allocate pending property reference fixture");
		goto out;
	}
	r=mm_map_area(mm,base,2*PAGE_SIZE,PROT_READ|PROT_WRITE,
		MAP_PRIVATE|MAP_ANONYMOUS,NULL,0);
	if(!r)r=mm_zero_user(mm,base,2*PAGE_SIZE);
	if(!r)r=ipcbus_path_reserve(manager,path,"path-test-ref",&generation);
	if(!r)r=ipcbus_pvalue_new(&src,&who,&value);
	if(!r){
		r=ipcbus_property_create(pending,NULL,path,name,0,0,0666,value,
			NULL,NULL,&property);
		value=NULL;
	}
	if(!r)pending->kernel=false;
	if(r){
		check(false,"create pending property reference fixture");
		goto out;
	}
	if((r=ipcbus_path_bind(manager,pending,path,manager->id,generation))){
		check(false,"bind pending property reference connection");
		goto out;
	}
	if(!(bus_file=file_new())){
		check(false,"allocate pending property bus file");
		goto out;
	}
	bus_file->ops=&ipcbus_bus_ops;
	bus_file->private=ipcbus_conn_get(pending);
	caller->mm=mm;
	caller->files=files;
	borrowed=true;
	if((busfd=fd_install(bus_file,0,0))<0){
		check(false,"install pending property bus file");
		goto out;
	}
	bus_file=NULL;
	if(!(property_file=file_new())){
		check(false,"allocate pending property descriptor");
		goto out;
	}
	property_file->ops=&ipcbus_property_ops;
	property_file->private=ipcbus_property_get(property);
	property_file->type=FILE_NORMAL;
	property_file->mode=S_IRUSR;
	property_file->flags=FILE_READ;
	strlcpy(property_file->name,"anon_inode:[ipcbus-property]",
		sizeof(property_file->name));
	if((propertyfd=fd_install(property_file,0,0))<0){
		property_file=NULL;
		check(false,"install pending property descriptor");
		goto out;
	}
	property_file=NULL;
	{
		struct ipcbus_prop_args args={
			.path=base,.name=base+128,.data=base+256,.len=0,
		};
		if(mm_copy_to_user(mm,base,path,strlen(path)+1)||
			mm_copy_to_user(mm,base+128,name,strlen(name)+1)||
			mm_copy_to_user(mm,base+512,&args,sizeof(args))){
			check(false,"prepare pending property syscall");
			goto out;
		}
		r=syscall_dispatch(SYS_ipcbus_property_set,(uintn_t)busfd,
			base+512,0,0,0,0);
		check(r==-EACCES,"pending property set is denied after lookup");
	}
	{
		struct ipcbus_prop_args get={
			.path=base,.name=base+128,.data=base+256,.len=0,
		};
		struct ipcbus_property_args create={
			.path=base,.name=base+128,.data=0,.len=0,
		};
		struct ipcbus_call_args call={
			.path=base,.name=base+128,.reply=base+768,.reply_cap=64,
		};
		struct ipcbus_reply_args reply={0};
		struct ipcbus_recv_args recv={.ents=base+896,.ents_cap=1};
		mm_copy_to_user(mm,base+640,&get,sizeof(get));
		mm_copy_to_user(mm,base+704,&create,sizeof(create));
		mm_copy_to_user(mm,base+1024,&call,sizeof(call));
		mm_copy_to_user(mm,base+1152,&reply,sizeof(reply));
		mm_copy_to_user(mm,base+1280,&recv,sizeof(recv));
		check(syscall_dispatch(SYS_ipcbus_property_get,busfd,base+640,0,0,0,0)==-EACCES,
			"pending property get is EACCES");
		check(syscall_dispatch(SYS_ipcbus_property,busfd,base+704,0,0,0,0)==-EACCES,
			"pending property creation is EACCES");
		check(syscall_dispatch(SYS_ipcbus_call,busfd,base+1024,0,0,0,0)==-EACCES,
			"pending synchronous call is EACCES");
		check(syscall_dispatch(SYS_ipcbus_call_async,busfd,base+1024,0,0,0,0)==-EACCES,
			"pending asynchronous call is EACCES");
		check(syscall_dispatch(SYS_ipcbus_reply,busfd,base+1152,0,0,0,0)==-EACCES,
			"pending reply is EACCES");
		check(syscall_dispatch(SYS_ipcbus_recv,busfd,base+1280,0,0,0,0)==-EACCES,
			"pending receive is EACCES");
	}
	{
		struct ipcbus_prop_item item={.prop=propertyfd};
		struct ipcbus_prop_many_args many={.items=base+1408,.count=1};
		mm_copy_to_user(mm,base+1408,&item,sizeof(item));
		mm_copy_to_user(mm,base+1536,&many,sizeof(many));
		check(syscall_dispatch(SYS_ipcbus_property_set_many,base+1536,
			0,0,0,0,0)==-EACCES,
			"pending property batch set is EACCES");
	}
	if(generation){
		int release_error=ESTALE;
		for(uint64_t candidate=generation;candidate<generation+4&&release_error;candidate++)
			release_error=ipcbus_path_release(manager,path,"path-test-ref",candidate);
		check(!release_error,
			"release the pending property reservation");
		generation=0;
	}
	fd_close(busfd);
	busfd=-1;
	if(propertyfd>=0){fd_close(propertyfd);propertyfd=-1;}
	ipcbus_property_destroy(property);
	property=NULL;
	check(ipcbus_alive_properties==alive,
		"denied pending property set releases its lookup reference");
out:
	if(busfd>=0)fd_close(busfd);
	if(propertyfd>=0)fd_close(propertyfd);
	if(property_file)file_unref(property_file);
	if(bus_file)file_unref(bus_file);
	if(borrowed){
		caller->mm=saved_mm;
		caller->files=saved_files;
	}
	if(files)fdtable_unref(files);
	if(mm)mm_unref(mm);
	if(property)ipcbus_property_destroy(property);
	if(value)ipcbus_pvalue_put(value);
	if(pending){
		ipcbus_conn_shutdown(pending);
		ipcbus_conn_put(pending);
	}
	if(generation)ipcbus_path_release(manager,path,"path-test-ref",generation);
}

static int path_selftest(void){
	const char*path="/system/test-path-lease";
	const char*partial_path="/system/test-path-lease-partial";
	const char*release_race_path="/system/test-path-lease-release-race";
	const char*release_parallel_path="/system/test-path-lease-release-parallel";
	const char*release_shutdown_path="/system/test-path-lease-release-shutdown";
	const char*lease_first_path="/system/test-path-lease-first";
	const char*owner_close_path="/system/test-path-owner-close";
	task*caller=task_current();
	uint8_t original=caller->aux_role;
	char original_unit[64];
	const char*other_path="/system/test-path-lease-other";
	uint64_t generation=0;
	uint64_t bound_generation=0;
	uint64_t other_generation=0;
	uint64_t partial_generation=0;
	uint64_t partial_release_generation=0;
	uint64_t release_race_generation=0;
	uint64_t release_race_release_generation=0;
	uint64_t lease_first_generation=0;
	uint64_t lease_first_release_generation=0;
	bool partial_owner_empty=false,partial_lease_empty=false;
	bool partial_owner_ref=false,partial_lease_ref=false;
	int error=0;
	ipcbus_conn*manager=ipcbus_conn_new(0,true,&error);
	ipcbus_conn*owner=ipcbus_conn_new(0,true,&error);
	ipcbus_conn*lease=ipcbus_conn_new(0,true,&error);
	ipcbus_conn*sibling=ipcbus_conn_new(0,true,&error);
	ipcbus_conn*revoked=ipcbus_conn_new(0,true,&error);
	ipcbus_conn*partial_owner=ipcbus_conn_new(0,true,&error);
	ipcbus_conn*partial_lease=ipcbus_conn_new(0,true,&error);
	ipcbus_conn*release_race_owner=ipcbus_conn_new(0,false,&error);
	ipcbus_conn*release_race_lease=ipcbus_conn_new(0,true,&error);
	ipcbus_conn*release_parallel_manager=ipcbus_conn_new(0,true,&error);
	ipcbus_conn*release_parallel_owner=ipcbus_conn_new(0,false,&error);
	ipcbus_conn*release_parallel_lease=ipcbus_conn_new(0,true,&error);
	ipcbus_conn*release_shutdown_manager=ipcbus_conn_new(0,true,&error);
	ipcbus_conn*release_shutdown_owner=ipcbus_conn_new(0,false,&error);
	ipcbus_conn*release_shutdown_lease=ipcbus_conn_new(0,true,&error);
	ipcbus_conn*lease_first_owner=ipcbus_conn_new(0,false,&error);
	ipcbus_conn*lease_first_lease=ipcbus_conn_new(0,true,&error);
	ipcbus_conn*idle_close=ipcbus_conn_new(0,true,&error);
	ipcbus_conn*owner_close=ipcbus_conn_new(0,false,&error);
	ipcbus_conn*owner_close_lease=ipcbus_conn_new(0,true,&error);
	strlcpy(original_unit,caller->aux_role_unit,sizeof(original_unit));
	passed=failed=0;
	if(!check(manager&&owner&&lease&&sibling&&revoked&&partial_owner&&partial_lease&&
		release_race_owner&&release_race_lease&&
		release_parallel_manager&&
		release_parallel_owner&&release_parallel_lease&&release_shutdown_owner&&
		release_shutdown_manager&&
		release_shutdown_lease&&
		lease_first_owner&&lease_first_lease&&idle_close&&owner_close&&
		owner_close_lease,
		"create reservation test connections"))goto out;
	caller->aux_role=AUX_ROLE_MANAGER;
	uint64_t owner_close_generation=0;
	check(!ipcbus_path_reserve(manager,owner_close_path,"path-test",
		&owner_close_generation),"reserve an owner-side close path");
	check(!ipcbus_path_bind(manager,owner_close,owner_close_path,
		owner_close_lease->id,owner_close_generation),"bind the owner-side close path");
	path_close_wait owner_close_wait={
		.lease=owner_close,
		.entered=completion_initiator("ipcbus-owner-close-entered"),
		.done=completion_initiator("ipcbus-owner-close-done"),
	};
	(void)mutex_lock_uninterruptible(&ipcbus_publication_lock);
	task*owner_close_worker=task_create_kernel_ex("ipcbus-owner-close",
		path_close_worker,&owner_close_wait,TASK_PRIORITY_DEFAULT,false);
	bool owner_close_started=owner_close_worker&&!task_start(owner_close_worker);
	bool owner_close_entered=false,owner_close_done=false;
	if(owner_close_started){
		owner_close_entered=wait_for_completion_timeout(&owner_close_wait.entered,1000)==0;
		owner_close_done=wait_for_completion_timeout(&owner_close_wait.done,1000)==0;
	}
	mutex_unlock(&ipcbus_publication_lock);
	if(owner_close_started)selftest_task_join(owner_close_worker,NULL);
	else if(owner_close_worker)task_free(owner_close_worker);
	check(owner_close_started&&owner_close_entered&&owner_close_done&&owner_close->closed,
		"owner-side close completes while publication is locked");
	ipcbus_conn_shutdown(owner_close_lease);
	path_close_wait idle_close_wait={
		.lease=idle_close,
		.entered=completion_initiator("ipcbus-idle-close-entered"),
		.done=completion_initiator("ipcbus-idle-close-done"),
	};
	(void)mutex_lock_uninterruptible(&ipcbus_publication_lock);
	task*idle_close_worker=task_create_kernel_ex("ipcbus-idle-close",path_close_worker,
		&idle_close_wait,TASK_PRIORITY_DEFAULT,false);
	if(check(idle_close_worker!=NULL,"start an idle path disconnect")){
		check(!task_start(idle_close_worker),"run an idle path disconnect");
		check(wait_for_completion_timeout(&idle_close_wait.entered,1000)==0&&
			wait_for_completion_timeout(&idle_close_wait.done,1000)==0,
			"an idle path disconnect skips the publication lock");
	}
	mutex_unlock(&ipcbus_publication_lock);
	if(idle_close_worker)selftest_task_join(idle_close_worker,NULL);
	caller->aux_role=AUX_ROLE_MANAGER;
	owner->kernel=false;
	if(!check(!ipcbus_path_reserve(manager,path,"path-test",&generation),"reserve a namespace node"))goto out;
	check(!ipcbus_path_observe(manager,path,true),"the manager activates its own reservation");
	check(ipcbus_path_observe(manager,path,false)==EACCES,"activation does not grant monitoring");
	check(ipcbus_path_bind(manager,owner,path,lease->id,generation+1)==ESTALE,"reject a stale binding generation");
	if(!check(!ipcbus_path_bind(manager,owner,path,lease->id,generation),"bind one publication connection"))goto out;
	check(ipcbus_path_release(manager,path,"path-test",generation)==ESTALE,"reject a stale release generation");
	caller->aux_role=AUX_ROLE_SERVICE;
	strlcpy(caller->aux_role_unit,"path-test",sizeof(caller->aux_role_unit));
	check(!ipcbus_path_claim(owner,path),"the designated service can publish");
	{
		int sub_error=0;
		ipcbus_sub*sub=ipcbus_sub_new(owner,NULL,0,&sub_error);
		check(!sub&&sub_error==EACCES,
			"a pending connection cannot create a subscription");
		if(sub)ipcbus_sub_put(sub);
	}
	{
		ipcbus_method*method=NULL;
		check(ipcbus_method_create(owner,NULL,path,"PendingMethod",0,0,0666,0,
			NULL,NULL,&method)==EACCES,
			"a pending publication cannot create a method");
		if(method)ipcbus_method_destroy(method);
	}
	{
		ipcbus_src src={0};
		ipcbus_sender who={0};
		ipcbus_pvalue*value=NULL;
		ipcbus_property*property=NULL;
		if(!ipcbus_pvalue_new(&src,&who,&value)){
			int result=ipcbus_property_create(owner,NULL,path,"Pending",0,0,
				0666,value,NULL,NULL,&property);
			value=NULL;
			check(result==EACCES,"a pending publication cannot create a property");
		}
		if(property)ipcbus_property_destroy(property);
		if(value)ipcbus_pvalue_put(value);
	}

	check(ipcbus_path_claim(sibling,path)==EACCES,"a sibling service connection cannot publish");
	check(ipcbus_path_observe(sibling,"/system",false)==EACCES,"ancestor monitors cannot bypass a reservation");
	ipcbus_entry*entry=NULL;
	if(!ipcbus_entry_get(IPCBUS_KIND_PATH,path,"",false,&entry)){
		spinlock_lock(&ipcbus_ns_lock);
		bool saved_complete=entry->security->complete;
		bound_generation=entry->security->generation;
		entry->security->owner_generation=entry->security->generation;
		entry->security->complete=false;
		spinlock_unlock(&ipcbus_ns_lock);
		caller->aux_role=AUX_ROLE_MANAGER;
		check(ipcbus_path_bind(manager,sibling,path,lease->id,bound_generation)==ECONNRESET,
			"path bind rejects an incomplete lease binding");
		caller->aux_role=AUX_ROLE_SERVICE;
		check(ipcbus_path_claim(owner,path)==EACCES,
			"publication rejects a missing path lease");
		spinlock_lock(&ipcbus_ns_lock);
		entry->security->complete=saved_complete;
		entry->security->owner_generation--;
		spinlock_unlock(&ipcbus_ns_lock);
		check(ipcbus_path_claim(owner,path)==EACCES,"publication checks the bound generation");
		spinlock_lock(&ipcbus_ns_lock);
		entry->security->owner_generation=entry->security->generation;
		spinlock_unlock(&ipcbus_ns_lock);
		ipcbus_entry_put(entry);
	}else check(false,"find reserved node");
	caller->aux_role=AUX_ROLE_MANAGER;
	check(!ipcbus_path_reserve(manager,other_path,"path-test",&other_generation),
		"reserve a second namespace node for lease rejection");
	check(ipcbus_path_bind(manager,sibling,other_path,0,other_generation)==ECONNRESET,
		"reject an empty lease bus");
	if(revoked)ipcbus_conn_shutdown(revoked);
	check(ipcbus_path_bind(manager,sibling,other_path,revoked->id,other_generation)==ECONNRESET,
		"reject a revoked lease bus");
	check(ipcbus_path_bind(manager,sibling,other_path,sibling->id,other_generation)==EINVAL,
		"reject the recipient's own lease bus");
	check(ipcbus_path_bind(manager,owner,other_path,sibling->id,other_generation)==EINVAL,
		"reject a second lease for an already bound owner");
	check(ipcbus_path_bind(manager,sibling,path,manager->id,bound_generation)==EBUSY,
		"reject another lease on an owned path");
	ipcbus_conn_shutdown(lease);
	check(owner->closed,"closing a distinct lifetime grantor shuts its publication connection");
	check(!owner->lease_bus&&ipcbus_path_claim(owner,path)==ECONNRESET,
		"closing a lifetime grantor revokes naming rights before provider cleanup");
	check(!ipcbus_path_release(manager,other_path,"path-test",other_generation),
		"release the second reservation after lease rejection");
	check(!ipcbus_path_reserve(manager,path,"path-test",&generation),"reservation survives owner loss");
	check(!ipcbus_path_release(manager,path,"path-test",generation),"unit removal releases its reservation");
	check(!ipcbus_path_reserve(manager,path,"path-test",&generation),"reserve again with a new generation");
	check(!ipcbus_path_bind(manager,sibling,path,manager->id,generation),"bind another publication connection");
	check(!ipcbus_path_reserve(manager,partial_path,"path-test",&partial_generation),
		"reserve a path for teardown fault injection");
	check(!ipcbus_path_bind(manager,partial_owner,partial_path,partial_lease->id,partial_generation),
		"bind the teardown fault-injection path");
	ipcbus_entry*partial_entry=NULL;
	if(!ipcbus_entry_get(IPCBUS_KIND_PATH,partial_path,"",false,&partial_entry)){
		spinlock_lock(&ipcbus_ns_lock);
		partial_entry->security->complete=false;
		spinlock_unlock(&ipcbus_ns_lock);
		ipcbus_conn_shutdown(partial_owner);
		spinlock_lock(&ipcbus_ns_lock);
		partial_release_generation=partial_entry->security->generation;
		partial_owner_empty=list_queue_empty(&partial_owner->anchors);
		partial_lease_empty=list_queue_empty(&partial_lease->leases);
		partial_owner_ref=partial_owner->refs==1;
		partial_lease_ref=partial_lease->refs==1;
		spinlock_unlock(&ipcbus_ns_lock);
		check(partial_owner->closed&&!partial_owner->lease_bus&&partial_owner_empty&&
			partial_lease_empty&&partial_owner_ref&&partial_lease_ref,
			"closing an owner unlinks a missing lease and returns refs");
		check(ipcbus_path_claim(sibling,partial_path)==EACCES,
			"an incomplete teardown binding remains denied");
		check(!ipcbus_path_release(manager,partial_path,"path-test",partial_release_generation),
			"reservation teardown removes the orphan lease node");
		ipcbus_conn_shutdown(partial_lease);
		spinlock_lock(&ipcbus_ns_lock);
		partial_owner_empty=list_queue_empty(&partial_owner->anchors);
		partial_lease_empty=list_queue_empty(&partial_lease->leases);
		partial_owner_ref=partial_owner->refs==1;
		partial_lease_ref=partial_lease->refs==1;
		spinlock_unlock(&ipcbus_ns_lock);
		check(partial_owner_empty&&partial_lease_empty&&partial_owner_ref&&partial_lease_ref,
			"closing owner then lease leaves lists empty and refs balanced");
		ipcbus_entry_put(partial_entry);
	}else check(false,"find teardown fault-injection path");
	check(!ipcbus_path_reserve(manager,release_race_path,"path-test",
		&release_race_generation),"reserve a manager release race path");
	check(!ipcbus_path_bind(manager,release_race_owner,release_race_path,
		release_race_lease->id,release_race_generation),
		"bind the manager release race path");
	ipcbus_entry*release_race_entry=NULL;
	if(!ipcbus_entry_get(IPCBUS_KIND_PATH,release_race_path,"",false,
		&release_race_entry)){
		spinlock_lock(&ipcbus_ns_lock);
		release_race_release_generation=release_race_entry->security->generation;
		spinlock_unlock(&ipcbus_ns_lock);
		ipcbus_entry_put(release_race_entry);
	}else check(false,"find manager release race path");
	path_release_race release_race={
		.manager=manager,
		.owner=release_race_owner,
		.sibling=sibling,
		.path=release_race_path,
		.generation=release_race_release_generation,
	};
	release_race_state=&release_race;
	ipcbus_path_revoke_test_hook=path_revoke_pause;
	caller->aux_role=AUX_ROLE_MANAGER;
	check(!ipcbus_path_release(manager,release_race_path,"path-test",
		release_race_release_generation)&&release_race_owner->closed&&
		release_race.create_result==ECONNRESET,
		"security revocation rejects publication before owner close");
	check(release_race.reserve_result==ECONNRESET&&
		release_race.reserve_other_result==EEXIST,
		"revoking path reservation checks identity first");
	check(release_race.bind_result==ECONNRESET&&
		release_race.bind_manager_result==EPERM&&
		release_race.bind_generation_result==ESTALE,
		"revoking path bind checks identity before state");
	check(release_race.release_manager_result==EPERM&&
		release_race.release_unit_result==EPERM&&
		release_race.release_generation_result==ESTALE,
		"revoking path release checks identity before state");
	check(release_race.claim_result==ECONNRESET&&
		release_race.claim_role_result==EACCES&&
		release_race.claim_unit_result==EACCES&&
		release_race.claim_sibling_result==EACCES,
		"revoking path authorization checks identity before state");
	ipcbus_path_revoke_test_hook=NULL;
	release_race_state=NULL;
	if(release_race.property)ipcbus_property_destroy(release_race.property);
	ipcbus_conn_shutdown(release_race_lease);
	path_parallel_release_case(release_parallel_manager,release_parallel_owner,
		release_parallel_lease,release_parallel_path);
	path_release_shutdown_case(release_shutdown_manager,release_shutdown_owner,
		release_shutdown_lease,release_shutdown_path);
	check(!ipcbus_path_reserve(manager,lease_first_path,"path-test",&lease_first_generation),
		"reserve a path for lease-first teardown");
	check(!ipcbus_path_bind(manager,lease_first_owner,lease_first_path,
		lease_first_lease->id,lease_first_generation),
		"bind the lease-first teardown path");
	{
		mm_struct*owner_mm=mm_new();
		file owner_bus={.ops=&ipcbus_bus_ops,
			.private=lease_first_owner};
		uintn_t address=0x56000000U;
		caller->aux_role=AUX_ROLE_SERVICE;
		strlcpy(caller->aux_role_unit,"path-test",sizeof(caller->aux_role_unit));
		int map_result=owner_mm?ipcbus_bus_ops.map_user(&owner_bus,owner_mm,
			address,0,PAGE_SIZE,VM_READ,VM_SHARED):ENOMEM;
		caller->aux_role=AUX_ROLE_MANAGER;
		check(!lease_first_owner->ceiling_pending,"the leased service sets the lease-first ceiling");
		if(!map_result)mm_unmap_area(owner_mm,address,PAGE_SIZE);
		if(owner_mm)mm_unref(owner_mm);
	}
	ipcbus_entry*lease_first_entry=NULL;
	if(!ipcbus_entry_get(IPCBUS_KIND_PATH,lease_first_path,"",false,
		&lease_first_entry)){
		caller->aux_role=AUX_ROLE_SERVICE;
		strlcpy(caller->aux_role_unit,"path-test",sizeof(caller->aux_role_unit));
		ipcbus_pvalue*lease_first_value=NULL;
		ipcbus_property*lease_first_property=NULL;
		int value_result=path_test_value(1,&lease_first_value);
		int property_result=value_result;
		if(!property_result)property_result=ipcbus_property_create(lease_first_owner,
			NULL,lease_first_path,"LeaseFirst",0,0,0600,
			lease_first_value,NULL,NULL,&lease_first_property);
		lease_first_value=NULL;
		check(!property_result&&lease_first_property,
			"create a lease-first owner property");
		path_shutdown_watch shutdown_watch={
			.entered=completion_initiator("ipcbus-owner-shutdown-watch-entered"),
		};
		ipcbus_kcall watch_call={.caller=lease_first_owner};
		check(!ipcbus_kcall_watch_bus(&watch_call,path_shutdown_watch_gone,
			&shutdown_watch,&shutdown_watch.watch),
			"watch the lease-first owner shutdown");
		caller->aux_role=AUX_ROLE_MANAGER;
		spinlock_lock(&ipcbus_ns_lock);
		lease_first_entry->security->complete=false;
		spinlock_unlock(&ipcbus_ns_lock);
		path_close_wait close_wait={
			.lease=lease_first_lease,
			.entered=completion_initiator("ipcbus-lease-close-entered"),
			.done=completion_initiator("ipcbus-lease-close-done"),
		};
		task*close_worker=NULL;
		bool close_started=false;
		(void)mutex_lock_uninterruptible(&ipcbus_publication_lock);
		close_worker=task_create_kernel_ex("ipcbus-lease-close",path_close_worker,
			&close_wait,TASK_PRIORITY_DEFAULT,false);
		if(check(close_worker!=NULL,"start the lease-first close worker")){
			close_started=!task_start(close_worker);
			check(close_started,"run the lease-first close worker");
		}
		if(close_started){
			check(wait_for_completion_timeout(&close_wait.entered,1000)==0,
				"lease-first close worker starts");
			check(wait_for_completion_timeout(&close_wait.done,1000)==ETIMEDOUT&&
				!lease_first_owner->closed,
				"lease teardown waits for the publication lock");
		}
		mutex_unlock(&ipcbus_publication_lock);
		if(close_started){
			check(!selftest_wait_completion(&shutdown_watch.entered),
				"owner shutdown watch reaches its callback");
			check(!selftest_task_join(close_worker,NULL),
				"lease-first close completes after watch publication");
		}else if(close_worker)task_free(close_worker);
		spinlock_lock(&ipcbus_ns_lock);
		lease_first_release_generation=lease_first_entry->security->generation;
		bool owner_empty=list_queue_empty(&lease_first_owner->anchors);
		bool lease_empty=list_queue_empty(&lease_first_lease->leases);
		spinlock_unlock(&ipcbus_ns_lock);
		check(lease_first_owner->closed&&!lease_first_owner->lease_bus&&owner_empty&&
			lease_empty,
			"closing a lease first shuts down its owner");
		check(shutdown_watch.bus==lease_first_owner->id&&
			!shutdown_watch.create_result&&shutdown_watch.publication,
			"owner shutdown watch may publish after publication unlock");
		ipcbus_kchannel_destroy(shutdown_watch.publication);
		ipcbus_kwatch_cancel(shutdown_watch.watch);
		ipcbus_property*found=NULL;
		check(ipcbus_property_lookup(lease_first_path,"LeaseFirst",NULL,0,&found,NULL)==ECONNRESET,
			"closing a lease first revokes an existing property");
		ipcbus_property_put(found);
		perm_cred denied={.uid=caller->euid+1,.gid=caller->egid+1};
		check(ipcbus_property_lookup(lease_first_path,"LeaseFirst",&denied,
			PERM_READ,&found,NULL)==EACCES&&!found,
			"property permissions are checked before the closed owner");
		ipcbus_writer path_writer;
		const void*path_data=NULL;
		size_t path_length=0;
		int path_count=0;
		int path_result;
		ipcbus_writer_init(&path_writer,NULL,0);
		ipcbus_write_map_begin(&path_writer);
		path_result=ipcbus_property_read_path(lease_first_path,NULL,NULL,
			&path_writer,&path_count);
		if(!path_result)ipcbus_write_map_end(&path_writer);
		if(!path_result)path_result=ipcbus_writer_finish(&path_writer,
			&path_data,&path_length);
		ipcbus_writer_fini(&path_writer);
		check(!path_result&&!path_count,
			"closed owner properties are absent from a path read");
		ipcbus_pvalue*write_value=NULL;
		value_result=path_test_value(2,&write_value);
		int32_t status=0;
		uint64_t version=0;
		int write_result=ECONNRESET;
		if(!value_result&&lease_first_property)write_result=ipcbus_property_write(
			lease_first_property,write_value,true,NULL,NULL,0,&status,&version);
		else ipcbus_pvalue_put(write_value);
		check(write_result==ECONNRESET,
			"closing a lease first rejects writes to its property");
		ipcbus_property_destroy(lease_first_property);
		spinlock_lock(&ipcbus_ns_lock);
		bool owner_ref=lease_first_owner->refs==1;
		bool lease_ref=lease_first_lease->refs==1;
		spinlock_unlock(&ipcbus_ns_lock);
		check(owner_ref&&lease_ref,
			"lease-first property teardown returns connection references");
		check(ipcbus_path_claim(sibling,lease_first_path)==EACCES,
			"lease-first teardown denies publication");
		check(!ipcbus_path_release(manager,lease_first_path,"path-test",
			lease_first_release_generation),
			"lease-first teardown removes the reservation");
		ipcbus_entry_put(lease_first_entry);
	}else check(false,"find lease-first teardown path");
	ipcbus_kproperty*read_race_property=NULL;
	path_read_remove_calls=0;
	check(!ipcbus_kproperty_create_lazy("/system/test-path-read-race",
		"Reset",0,0444,NULL,path_read_reset,NULL,&read_race_property),
		"create a reset getter for path-read replacement");
	path_read_remove_property=(ipcbus_property*)read_race_property;
	ipcbus_property_read_path_test_hook=path_read_remove_closed_entry;
	ipcbus_writer race_writer;
	const void*race_data=NULL;
	size_t race_length=0;
	int race_count=0;
	int race_result;
	ipcbus_writer_init(&race_writer,NULL,0);
	ipcbus_write_map_begin(&race_writer);
	race_result=ipcbus_property_read_path("/system/test-path-read-race",
		NULL,NULL,&race_writer,&race_count);
	if(!race_result)ipcbus_write_map_end(&race_writer);
	if(!race_result)race_result=ipcbus_writer_finish(&race_writer,
		&race_data,&race_length);
	ipcbus_writer_fini(&race_writer);
	ipcbus_property_read_path_test_hook=NULL;
	check(!race_result&&!race_count&&path_read_remove_calls==1&&
		!path_read_remove_property,
		"a replaced property is absent after its getter returns ECONNRESET");
	ipcbus_conn_shutdown(manager);
	check(sibling->closed,"closing the reserving manager revokes its delegation");
	path_property_closed_case();
	path_disconnect_race_case();
	path_publication_lock_case();
out:
	caller->aux_role=original;
	strlcpy(caller->aux_role_unit,original_unit,sizeof(caller->aux_role_unit));
	ipcbus_conn*connections[]={manager,owner,lease,sibling,revoked,partial_owner,
		partial_lease,release_race_owner,release_race_lease,release_parallel_manager,
		release_parallel_owner,release_parallel_lease,release_shutdown_manager,
		release_shutdown_owner,release_shutdown_lease,lease_first_owner,
		lease_first_lease,idle_close,owner_close,owner_close_lease};
	for(size_t index=0;index<ARRAY_SIZE(connections);index++)if(connections[index]){
		ipcbus_conn_shutdown(connections[index]);
		ipcbus_conn_put(connections[index]);
	}
	log_info("path reservation self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

static void property_batch_gate_test(void){
	const uintn_t base=0x54000000;
	const uint64_t cap=UINT64_C(1)<<NS_CAP_FOWNER;
	task*caller=task_current();
	mm_struct*saved_mm=caller->mm,*mm=mm_new();
	fd_table*saved_files=caller->files,*files=fdtable_new();
	ipcbus_conn*owner=NULL;
	ipcbus_property*cap_property=NULL,*readonly=NULL;
	file*cap_file=NULL,*readonly_file=NULL;
	ipcbus_src src={.kptr="",.len=0};
	ipcbus_sender who={0};
	ipcbus_pvalue*value=NULL;
	uint64_t saved_effective=caller->cap_effective;
	uint64_t saved_permitted=caller->cap_permitted;
	unsigned values_before=ipcbus_alive_values;
#ifdef CONFIG_FULL_SELFTEST
	unsigned int releases_before = ipcbus_value_releases;
#endif
	int capfd=-1,readonlyfd=-1,error=0,r;
	bool borrowed=false,limited=true;
	struct ipcbus_prop_item item;
	struct ipcbus_prop_many_args many;
	if(!mm||!files){
		check(false,"allocate property batch gate fixture");
		goto out;
	}
	caller->cap_effective&=~cap;
	caller->cap_permitted&=~cap;
	owner=ipcbus_conn_new(0,false,&error);
	if(!owner){
		check(false,"create the property batch owner connection");
		goto out;
	}
	if(!ipcbus_pvalue_new(&src,&who,&value)){
		r=ipcbus_property_create(owner,NULL,"/system/test-property-batch",
			"Capability",0,IPCBUS_PROP_CAP(NS_CAP_FOWNER),0666,value,
			NULL,NULL,&cap_property);
		value=NULL;
	}else r=ENOMEM;
	if(r||!cap_property){
		check(false,"create the capability-gated batch property");
		goto out;
	}
	if(!ipcbus_pvalue_new(&src,&who,&value)){
		r=ipcbus_property_create(owner,NULL,"/system/test-property-batch",
			"Readonly",0,IPCBUS_PROP_READONLY|IPCBUS_PROP_REVIEW,0666,value,
			NULL,NULL,&readonly);
		value=NULL;
	}else r=ENOMEM;
	if(r||!readonly){
		check(false,"create the read-only batch property");
		goto out;
	}
	caller->cap_effective=saved_effective;
	caller->cap_permitted=saved_permitted;
	limited=false;
	if(mm_map_area(mm,base,2*PAGE_SIZE,PROT_READ|PROT_WRITE,
		MAP_PRIVATE|MAP_ANONYMOUS,NULL,0)||mm_zero_user(mm,base,2*PAGE_SIZE)){
		check(false,"map property batch syscall memory");
		goto out;
	}
	caller->mm=mm;
	caller->files=files;
	borrowed=true;
	if(!(cap_file=file_new())||!(readonly_file=file_new())){
		check(false,"allocate property batch descriptors");
		goto out;
	}
	cap_file->ops=&ipcbus_property_ops;
	cap_file->private=ipcbus_property_get(cap_property);
	cap_file->type=FILE_NORMAL;
	cap_file->mode=S_IRUSR;
	cap_file->flags=FILE_READ;
	strlcpy(cap_file->name,"anon_inode:[ipcbus-property]",sizeof(cap_file->name));
	if((capfd=fd_install(cap_file,0,0))<0){
		cap_file=NULL;
		check(false,"install capability batch descriptor");
		goto out;
	}
	cap_file=NULL;
	readonly_file->ops=&ipcbus_property_ops;
	readonly_file->private=ipcbus_property_get(readonly);
	readonly_file->type=FILE_NORMAL;
	readonly_file->mode=S_IRUSR;
	readonly_file->flags=FILE_READ;
	strlcpy(readonly_file->name,"anon_inode:[ipcbus-property]",
		sizeof(readonly_file->name));
	if((readonlyfd=fd_install(readonly_file,0,0))<0){
		readonly_file=NULL;
		check(false,"install read-only batch descriptor");
		goto out;
	}
	readonly_file=NULL;
	item=(struct ipcbus_prop_item){.prop=capfd};
	many=(struct ipcbus_prop_many_args){.items=base+1408,.count=1};
	mm_copy_to_user(mm,base+1408,&item,sizeof(item));
	mm_copy_to_user(mm,base+1536,&many,sizeof(many));
	check(syscall_dispatch(SYS_ipcbus_property_set_many,base+1536,
		0,0,0,0,0)==-EACCES,
		"a batch cannot regain a capability below its owner ceiling");
	values_before=ipcbus_alive_values;
#ifdef CONFIG_FULL_SELFTEST
	releases_before = ipcbus_value_releases;
#endif
	item.prop=readonlyfd;
	mm_copy_to_user(mm,base+1408,&item,sizeof(item));
	r=syscall_dispatch(SYS_ipcbus_property_set_many,base+1536,0,0,0,0,0);
	bool release_ok = true;
#ifdef CONFIG_FULL_SELFTEST
	release_ok = ipcbus_value_releases == releases_before + 1;
#endif

	bool batch_ok = r == -EACCES && ipcbus_alive_values == values_before && release_ok;

	check(batch_ok, "a rejected property batch releases its handed value once");
out:
	if(limited){
		caller->cap_effective=saved_effective;
		caller->cap_permitted=saved_permitted;
	}
	if(capfd>=0)fd_close(capfd);
	if(readonlyfd>=0)fd_close(readonlyfd);
	if(cap_file)file_unref(cap_file);
	if(readonly_file)file_unref(readonly_file);
	if(borrowed){
		caller->mm=saved_mm;
		caller->files=saved_files;
	}
	if(files)fdtable_unref(files);
	if(mm)mm_unref(mm);
	if(cap_property)ipcbus_property_destroy(cap_property);
	if(readonly)ipcbus_property_destroy(readonly);
	if(value)ipcbus_pvalue_put(value);
	if(owner){
		ipcbus_conn_shutdown(owner);
		ipcbus_conn_put(owner);
	}
}
REGISTER_DRIVER_SELFTEST(path_lease,"path-lease","generation and lifetime scoped path delegation",path_selftest,SELFTEST_DEFAULT);

static int pending_property_selftest(void){
	task*caller=task_current();
	uint8_t role=caller->aux_role;
	char unit[64];
	ipcbus_conn*manager;
	int error=0;
	strlcpy(unit,caller->aux_role_unit,sizeof(unit));
	passed=failed=0;
	caller->aux_role=AUX_ROLE_MANAGER;
	manager=ipcbus_conn_new(0,true,&error);
	if(manager){
		pending_property_ref_test(manager);
		property_batch_gate_test();
		ipcbus_conn_shutdown(manager);
		ipcbus_conn_put(manager);
	}else check(false,"create pending property manager connection");
	caller->aux_role=role;
	strlcpy(caller->aux_role_unit,unit,sizeof(caller->aux_role_unit));
	log_info("pending property self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(ipcbus_pending_property,"ipcbus-pending-property",
	"pending property gates and reference lifetime",pending_property_selftest,
	SELFTEST_DEFAULT);
