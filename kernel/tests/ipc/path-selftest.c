#include"../../ipc/ipcbus/ipcbus-private.h"
#include<kernel/tests/selftest.h>

static unsigned passed,failed;

static bool check(bool good,const char*name){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",name);}
	return good;
}

static int path_selftest(void){
	const char*path="/system/test-path-lease";
	const char*partial_path="/system/test-path-lease-partial";
	const char*lease_first_path="/system/test-path-lease-first";
	task*caller=task_current();
	uint8_t original=caller->aux_role;
	char original_unit[64];
	const char*other_path="/system/test-path-lease-other";
	uint64_t generation=0;
	uint64_t bound_generation=0;
	uint64_t other_generation=0;
	uint64_t partial_generation=0;
	uint64_t partial_release_generation=0;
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
	ipcbus_conn*lease_first_owner=ipcbus_conn_new(0,true,&error);
	ipcbus_conn*lease_first_lease=ipcbus_conn_new(0,true,&error);
	strlcpy(original_unit,caller->aux_role_unit,sizeof(original_unit));
	passed=failed=0;
	if(!check(manager&&owner&&lease&&sibling&&revoked&&partial_owner&&partial_lease&&
		lease_first_owner&&lease_first_lease,
		"create reservation test connections"))goto out;
	caller->aux_role=AUX_ROLE_MANAGER;
	if(!check(!ipcbus_path_reserve(manager,path,"path-test",&generation),"reserve a namespace node"))goto out;
	check(ipcbus_path_bind(manager,owner,path,lease->id,generation+1)==ESTALE,"reject a stale binding generation");
	if(!check(!ipcbus_path_bind(manager,owner,path,lease->id,generation),"bind one publication connection"))goto out;
	check(ipcbus_path_release(manager,path,"path-test",generation)==ESTALE,"reject a stale release generation");
	caller->aux_role=AUX_ROLE_SERVICE;
	strlcpy(caller->aux_role_unit,"path-test",sizeof(caller->aux_role_unit));
	check(!ipcbus_path_claim(owner,path),"the designated service can publish");
	check(ipcbus_path_claim(sibling,path)==EACCES,"a sibling service connection cannot publish");
	check(ipcbus_path_observe(sibling,"/system")==EACCES,"ancestor monitors cannot bypass a reservation");
	ipcbus_entry*entry=NULL;
	if(!ipcbus_entry_get(IPCBUS_KIND_PATH,path,"",false,&entry)){
		spinlock_lock(&ipcbus_ns_lock);
		ipcbus_conn*saved_lease=entry->security->lease;
		bound_generation=entry->security->generation;
		entry->security->owner_generation=entry->security->generation;
		entry->security->lease=NULL;
		spinlock_unlock(&ipcbus_ns_lock);
		caller->aux_role=AUX_ROLE_MANAGER;
		check(ipcbus_path_bind(manager,sibling,path,lease->id,bound_generation)==ECONNRESET,
			"path bind rejects an incomplete lease binding");
		caller->aux_role=AUX_ROLE_SERVICE;
		check(ipcbus_path_claim(owner,path)==EACCES,
			"publication rejects a missing path lease");
		spinlock_lock(&ipcbus_ns_lock);
		entry->security->lease=saved_lease;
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
		partial_entry->security->lease=NULL;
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
	check(!ipcbus_path_reserve(manager,lease_first_path,"path-test",&lease_first_generation),
		"reserve a path for lease-first teardown");
	check(!ipcbus_path_bind(manager,lease_first_owner,lease_first_path,
		lease_first_lease->id,lease_first_generation),
		"bind the lease-first teardown path");
	ipcbus_entry*lease_first_entry=NULL;
	if(!ipcbus_entry_get(IPCBUS_KIND_PATH,lease_first_path,"",false,
		&lease_first_entry)){
		spinlock_lock(&ipcbus_ns_lock);
		lease_first_entry->security->lease=NULL;
		spinlock_unlock(&ipcbus_ns_lock);
		ipcbus_conn_shutdown(lease_first_lease);
		spinlock_lock(&ipcbus_ns_lock);
		lease_first_release_generation=lease_first_entry->security->generation;
		bool owner_empty=list_queue_empty(&lease_first_owner->anchors);
		bool lease_empty=list_queue_empty(&lease_first_lease->leases);
		bool owner_ref=lease_first_owner->refs==1;
		bool lease_ref=lease_first_lease->refs==1;
		spinlock_unlock(&ipcbus_ns_lock);
		check(lease_first_owner->closed&&!lease_first_owner->lease_bus&&owner_empty&&
			lease_empty&&owner_ref&&lease_ref,
			"closing a lease first shuts down its owner");
		check(ipcbus_path_claim(sibling,lease_first_path)==EACCES,
			"lease-first teardown denies publication");
		check(!ipcbus_path_release(manager,lease_first_path,"path-test",
			lease_first_release_generation),
			"lease-first teardown removes the reservation");
		ipcbus_entry_put(lease_first_entry);
	}else check(false,"find lease-first teardown path");
	ipcbus_conn_shutdown(manager);
	check(sibling->closed,"closing the reserving manager revokes its delegation");
out:
	caller->aux_role=original;
	strlcpy(caller->aux_role_unit,original_unit,sizeof(caller->aux_role_unit));
	ipcbus_conn*connections[]={manager,owner,lease,sibling,revoked,partial_owner,
		partial_lease,lease_first_owner,lease_first_lease};
	for(size_t index=0;index<ARRAY_SIZE(connections);index++)if(connections[index]){
		ipcbus_conn_shutdown(connections[index]);
		ipcbus_conn_put(connections[index]);
	}
	log_info("path reservation self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(path_lease,"path-lease","generation and lifetime scoped path delegation",path_selftest,SELFTEST_DEFAULT);
