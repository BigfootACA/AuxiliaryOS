// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "ipcbus-default-test"
#include"../../ipc/ipcbus/ipcbus-private.h"
#include<kernel/tests/selftest.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/ns/capable.h>
#include<kernel/mm/vma.h>
#include<kernel/task/fd.h>
#include<kernel/task/syscall.h>
#include<sys/mman.h>
#include<sys/window.h>

static unsigned passed,failed;

static void check(bool good,const char*name){
	if(good)passed++;
	else{
		failed++;
		log_error("FAIL: %s",name);
	}
}

static int noop(ipcbus_kcall*call,void*data){
	(void)call;
	(void)data;
	return 0;
}

static void matching_role(perm_cred*cred,const ipcbus_perm*perm){
	cred->role=perm->service[0]?AUX_ROLE_SERVICE:perm->role_flags?AUX_ROLE_ADMIN:AUX_ROLE_NONE;
	strlcpy(cred->unit,perm->service,sizeof(cred->unit));
}

static bool denied_method(const char*path,const char*name,perm_cred*cred){
	ipcbus_method*found=NULL;
	int r=ipcbus_call_lookup(path,name,cred,&found);
	if(found)ipcbus_method_put(found);
	return r==EACCES;
}

static void method_permissions(void){
	ipcbus_entry*entries[128];
	char path[IPCBUS_PATH_MAX]="/",name[IPCBUS_NAME_MAX]="";
	uint8_t kind=0;
	bool more=true;
	perm_cred user={.uid=1000,.gid=1000,.bus=1};
	perm_cred root={.bus=1};
	unsigned tested=0;
	security_subject_capture(NULL,&user.security);
	root.security=user.security;
	(void)ipcbus_namespace_prepare("/");
	while(more){
		size_t n=ipcbus_entry_page("/",path,name,kind,entries,ARRAY_SIZE(entries),&more);
		if(!n)break;
		for(size_t i=0;i<n;i++){
			ipcbus_entry*entry=entries[i];
			ipcbus_method*method=NULL;
			ipcbus_perm saved;
			bool allowed;
			strlcpy(path,entry->key,sizeof(path));
			strlcpy(name,entry->name,sizeof(name));
			kind=entry->kind;
			if(kind!=IPCBUS_KIND_METHOD||ipcbus_call_lookup(path,name,NULL,&method))goto next;
			spinlock_lock(&entry->lock);
			saved=method->perm;
			spinlock_unlock(&entry->lock);
			if(saved.acl||saved.device_acl||saved.publication||
				saved.service[0]||saved.peer_bus)goto next;
			user.bus=root.bus=saved.owner_bus?:1;
			if(saved.role_flags||saved.service[0]){
				root.caps=NS_CAP_FULL;
				root.role=AUX_ROLE_NONE;
				root.unit[0]=0;
				check(denied_method(path,name,&root),
					"roleless root cannot call a system-only method");
				if(saved.role_flags&IPCBUS_ADMIN_ONLY){
					root.role=AUX_ROLE_SERVICE;
					check(denied_method(path,name,&root),
						"a service with full capabilities cannot call an admin method");
					root.role=AUX_ROLE_MANAGER;
					check(denied_method(path,name,&root),
						"the manager is not the administrator");
				}
				if(saved.service[0]){
					root.role=AUX_ROLE_SERVICE;
					check(denied_method(path,name,&root),
						"the service role alone cannot call a named service method");
				}
				root.caps=0;
			}
			matching_role(&user,&saved);
			matching_role(&root,&saved);
			uint32_t user_bits=saved.uid==user.uid?saved.mode>>6:
				saved.gid==user.gid?saved.mode>>3:saved.mode;
			allowed=ipcbus_perm_allows_locked(&saved,&user,PERM_EXEC);
			check(allowed==!!(user_bits&1),
				"the published mode controls an unrelated UID");
			uint32_t root_bits=!saved.uid?saved.mode>>6:!saved.gid?saved.mode>>3:saved.mode;
			allowed=ipcbus_perm_allows_locked(&saved,&root,PERM_EXEC);
			check(allowed==!!(root_bits&1),"the published execute bits control root without capabilities");
			root.caps=NS_CAP_FULL;
			check(ipcbus_perm_allows_locked(&saved,&root,PERM_EXEC),
				"a declared executable method admits privileged root with its required identity");
			root.caps=0;
			perm_cred member={.security=user.security,.uid=saved.uid==1001?1002:1001,
				.gid=saved.gid,.bus=user.bus};
			matching_role(&member,&saved);
			allowed=ipcbus_perm_allows_locked(&saved,&member,PERM_EXEC);
			check(allowed==!!(saved.mode&0010),"the published group execute bit controls group members");
			ipcbus_method_put(method);
			tested++;
next:
			ipcbus_entry_put(entry);
		}
	}
	check(tested>=59,"exercise at least the audited kernel methods");
	log_info("tested published access for %u methods",tested);
}

static void registration_denial(void){
	task*self=task_current();
	mm_struct*mm=mm_new(),*saved_mm=self->mm;
	fd_table*files=fdtable_new(),*saved_files=self->files;
	uid_t saved_uid=self->euid;
	gid_t saved_gid=self->egid;
	uint64_t saved_caps=self->cap_effective;
	const uintn_t base=0x52000000;
	static const char path[]="/system/config",name[]="Get";
	struct ipcbus_reg_args reg={.path=base,.name=base+128};
	ipcbus_method*existing=NULL;
	int bus=-1,r=ENOMEM;
	bool borrowed=false;
	if(!mm||!files)goto out;
	r=ipcbus_call_lookup(path,name,NULL,&existing);
	if(existing)ipcbus_method_put(existing);
	check(r==ENOENT,"config Get is absent before userspace starts");
	if(r!=ENOENT)goto out;
	r=mm_map_area(mm,base,PAGE_SIZE,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,NULL,0);
	if(r)goto out;
	if((r=mm_zero_user(mm,base,PAGE_SIZE)))goto out;
	if((r=mm_copy_to_user(mm,base,path,sizeof(path))))goto out;
	if((r=mm_copy_to_user(mm,base+128,name,sizeof(name))))goto out;
	if((r=mm_copy_to_user(mm,base+256,&reg,sizeof(reg))))goto out;
	self->mm=mm;self->files=files;self->euid=1000;self->egid=1000;
	self->cap_effective=0;borrowed=true;
	bus=(int)syscall_dispatch(SYS_ipcbus_create,0,0,0,0,0,0);
	if(bus<0){r=-bus;goto out;}
	intn_t result=syscall_dispatch(SYS_ipcbus_method,(uintn_t)bus,base+256,0,0,0,0);
	check(result==-EACCES,"uid 1000 cannot register /system/config/Get before service boot");
	if(result>=0)fd_close((int)result);
	static const char kernel_path[]="/kernel";
	if(!mm_copy_to_user(mm,base,kernel_path,sizeof(kernel_path))){
		reg.flags=IPCBUS_REG_MONITOR;
		if(!mm_copy_to_user(mm,base+256,&reg,sizeof(reg))){
			result=syscall_dispatch(SYS_ipcbus_subscribe,(uintn_t)bus,base+256,0,0,0,0);
			check(result==-EACCES,"an ordinary UID cannot monitor /kernel");
			if(result>=0)fd_close((int)result);
			fd_close(bus);
			self->cap_effective=1ULL<<NS_CAP_IPC_OWNER;
			bus=(int)syscall_dispatch(SYS_ipcbus_create,0,0,0,0,0,0);
			result=syscall_dispatch(SYS_ipcbus_subscribe,(uintn_t)bus,base+256,0,0,0,0);
			check(result==-EACCES,"IPC_OWNER cannot monitor /kernel");
			if(result>=0)fd_close((int)result);
			reg.flags=IPCBUS_REG_ACTIVATOR;
			if(!mm_copy_to_user(mm,base+256,&reg,sizeof(reg))){
				result=syscall_dispatch(SYS_ipcbus_subscribe,(uintn_t)bus,base+256,0,0,0,0);
				check(result==-EACCES,"IPC_OWNER cannot activate a reserved /kernel name");
				if(result>=0)fd_close((int)result);
			}
		}
	}
	r=0;
out:
	check(!r,"prepare pre-service registration syscall fixture");
	if(borrowed){
		if(bus>=0)fd_close(bus);
		self->mm=saved_mm;self->files=saved_files;
		self->euid=saved_uid;self->egid=saved_gid;self->cap_effective=saved_caps;
	}
	if(files)fdtable_unref(files);
	if(mm)mm_unref(mm);
}

static void prefix_denials(void){
	task*self=task_current();
	mm_struct*probe=mm_new(),*saved_mm=self->mm;
	uid_t saved_uid=self->euid;
	gid_t saved_gid=self->egid;
	uint32_t saved_ngroups=self->ngroups;
	uint64_t saved_caps=self->cap_effective;
	if(!probe){
		check(false,"allocate a userspace naming probe");
		return;
	}
	self->mm=probe;self->euid=1000;self->egid=1000;
	self->ngroups=0;self->cap_effective=0;
	check(!ipcbus_policy_allows("/system/config"),
		"uid 1000 cannot name an unclaimed system service");
	check(!ipcbus_policy_allows("/apps/unclaimed")&&!ipcbus_policy_allows("/user/unclaimed")&&
		!ipcbus_policy_allows("/kernel/unclaimed")&&!ipcbus_policy_allows("/kernelx/unclaimed"),
		"every unclaimed prefix defaults to strict");
	check(!ipcbus_policy_set("/user/default-test",1000,-1),"delegate a user prefix");
	check(ipcbus_policy_allows("/user/default-test/child")&&!ipcbus_policy_allows("/user/default-test-sibling"),
		"a grant covers complete path components");
	check(!ipcbus_policy_set("/user/default-test/private",2000,-1)&&
		!ipcbus_policy_allows("/user/default-test/private"),"the longest matching grant decides");
	(void)ipcbus_policy_remove("/user/default-test/private");
	(void)ipcbus_policy_remove("/user/default-test");
	perm_cred monitor={.uid=1000,.gid=1000};
	ipcbus_entry *unclaimed = NULL;
	ipcbus_entry *reserved = NULL;
	int entry_error = ipcbus_entry_get(IPCBUS_KIND_METHOD, "/kernelx/default-test",
		"Act", true, &unclaimed);
	int reserved_error = ipcbus_entry_get(IPCBUS_KIND_METHOD, "/kernel/default-test",
		"Act", true, &reserved);

	security_subject_capture(NULL,&monitor.security);
	check(!entry_error, "create unclaimed prefix fixture");
	check(!reserved_error, "create reserved prefix fixture");
	check(!ipcbus_policy_set("/kernel/default-test",1000,-1),"prepare a reserved-prefix rule");
	check(!ipcbus_policy_may_see_path("/kernel/default-test/child",&monitor),
		"a prefix grant cannot expose a reserved kernel path");
	monitor.caps=1ULL<<NS_CAP_IPC_OWNER;
	check(!ipcbus_policy_may_see_path("/kernel/default-test/child",&monitor),
		"IPC_OWNER cannot see a reserved kernel path");
	self->cap_effective=monitor.caps;
	check(!ipcbus_policy_may_monitor("/kernel/default-test")&&
		!ipcbus_policy_owns("/kernel/default-test"),"capabilities never grant userspace a reserved prefix");
	check(!ipcbus_policy_allows("/kernelx/default-test"),
		"IPC_OWNER cannot publish to an unclaimed prefix");
	check(!ipcbus_policy_may_monitor("/kernelx/default-test"),
		"IPC_OWNER cannot monitor an unclaimed prefix");
	check(!ipcbus_policy_may_see_path("/kernelx/default-test", &monitor),
		"IPC_OWNER cannot see an unclaimed prefix");
	if (unclaimed)
		check(!ipcbus_policy_may_hold(unclaimed, &monitor),
			"IPC_OWNER cannot hold an unclaimed prefix");
	monitor.caps = 1ULL << NS_CAP_SYS_ADMIN;
	self->cap_effective = monitor.caps;
	check(ipcbus_policy_allows("/kernelx/default-test") &&
		ipcbus_policy_may_monitor("/kernelx/default-test") &&
		ipcbus_policy_may_see_path("/kernelx/default-test", &monitor) &&
		unclaimed && ipcbus_policy_may_hold(unclaimed, &monitor),
		"SYS_ADMIN can access an unclaimed non-kernel prefix");
	check(!ipcbus_policy_may_monitor("/kernel/default-test") &&
		!ipcbus_policy_may_see_path("/kernel/default-test", &monitor),
		"SYS_ADMIN cannot cross the reserved kernel boundary");
	perm_cred root={.uid=0,.gid=0};
	security_subject_capture(NULL,&root.security);
	ipcbus_entry*restricted=NULL;
	int restricted_error=ipcbus_entry_get(
		IPCBUS_KIND_METHOD,"/kernelx/root-policy","Act",true,&restricted
	);
	check(!restricted_error&&restricted,"create a prefix-owned root policy fixture");
	check(!ipcbus_policy_set("/kernelx/root-policy",2000,-1),
		"restrict the root policy fixture to another owner");
	self->euid=0;
	self->cap_effective=0;
	check(!ipcbus_policy_allows("/kernelx/root-policy")&&
		!ipcbus_policy_may_see_path("/kernelx/root-policy",&root)&&
		restricted&&!ipcbus_policy_may_hold(restricted,&root),
		"root without capabilities cannot publish, see or hold another owner's path");
	self->euid=1000;
	self->cap_effective=1ULL<<NS_CAP_SYS_ADMIN;
	perm_cred admin={.uid=1000,.gid=1000,.caps=1ULL<<NS_CAP_SYS_ADMIN};
	security_subject_capture(self,&admin.security);
	check(ipcbus_policy_allows("/kernelx/root-policy")&&
		ipcbus_policy_may_see_path("/kernelx/root-policy",&admin)&&
		restricted&&ipcbus_policy_may_hold(restricted,&admin),
		"non-root SYS_ADMIN uses one rule for publication, visibility and holding");
	(void)ipcbus_policy_remove("/kernelx/root-policy");
	if(restricted)ipcbus_entry_put(restricted);
	self->euid=0;
	self->cap_effective=0;
	check(!ipcbus_policy_allows("/kernel/default-test")&&
		!ipcbus_policy_may_monitor("/kernel/default-test")&&
		!ipcbus_policy_owns("/kernel/default-test")&&
		!ipcbus_policy_may_see_path("/kernel/default-test",&root)&&
		reserved&&!ipcbus_policy_may_hold(reserved,&root),
		"root cannot publish, see or hold a reserved kernel path");
	if(reserved)ipcbus_entry_put(reserved);
	if (unclaimed)
		ipcbus_entry_put(unclaimed);
	self->cap_effective = 1ULL << NS_CAP_IPC_OWNER;
	self->euid=0;
	check(!ipcbus_policy_may_monitor("/kernel/default-test")&&
		!ipcbus_policy_owns("/kernel/default-test"),"userspace root with IPC_OWNER cannot own or monitor /kernel");
	self->cap_effective=0;
	self->mm=NULL;
	check(ipcbus_policy_may_monitor("/kernel/default-test")&&ipcbus_policy_owns("/kernel/default-test"),
		"kernel tasks retain trusted prefix access");
	self->mm=probe;
	self->cap_effective=0;
	(void)ipcbus_policy_remove("/kernel/default-test");
	self->euid=0;
	check(!ipcbus_policy_allows("/system/default-test"),
		"root without capabilities cannot publish under an unclaimed prefix");
	self->mm=saved_mm;self->euid=saved_uid;self->egid=saved_gid;
	self->ngroups=saved_ngroups;self->cap_effective=saved_caps;
	mm_unref(probe);
}

static void group_permissions(void){
	static const char path[]="/ipcbus-policy-test/object";
	ipcbus_kmethod*method=NULL;
	perm_cred member={.uid=1000,.gid=IPCBUS_GROUP_NETADMIN};
	perm_cred other={.uid=1000,.gid=1000};
	security_subject_capture(NULL,&member.security);
	other.security=member.security;
	int r=ipcbus_kmethod_create_group("/kernel/test/default-group","Act",0,IPCBUS_GROUP_NETADMIN,0750,noop,NULL,&method);
	check(!r,"create with an atomic mode and group policy");
	if(r)return;
	check(method->perm.mode==0750&&method->perm.gid==IPCBUS_GROUP_NETADMIN,
		"the published method has its declared group and mode");
	check(ipcbus_perm_allows(method->entry,&method->perm,&member,PERM_EXEC),"the primary group may call");
	check(!ipcbus_perm_allows(method->entry,&method->perm,&other,PERM_EXEC),"an unrelated group cannot call");
	other.ngroups=1;other.groups[0]=IPCBUS_GROUP_NETADMIN;
	check(ipcbus_perm_allows(method->entry,&method->perm,&other,PERM_EXEC),"a supplementary group may call");
	ipcbus_kmethod_destroy(method);
	r=ipcbus_policy_set(path,0,IPCBUS_GROUP_NETADMIN);
	check(!r,"delegate a non-kernel object path to its service group");
	if(r)return;

	static const kobject_bus_method methods[]={
		{.name="Act",.call=noop,.mode=0750,.group=IPCBUS_GROUP_NETADMIN},
	};
	static const kobject_bus_desc desc={
		.methods=methods,.nmethods=ARRAY_SIZE(methods),
	};
	kobject_bus*object=NULL;
	r=kobject_bus_register(path,&desc,NULL,&object);
	check(!r,"register a group-authorized object method");
	if(r){(void)ipcbus_policy_remove(path);return;}
	method=NULL;
	r=ipcbus_call_lookup(path,"Act",&member,&method);
	check(!r,"the common object dispatcher admits the declared group");
	if(!r){
		ipcbus_kcall call={.cred=&member,.who={.uid=member.uid,.gid=member.gid}};
		int32_t status=-1;
		r=ipcbus_kmethod_invoke(method,&call,&status);
		check(!r&&!status,"the object handler admits the declared group member");
		ipcbus_method_put(method);
	}
	kobject_bus_unregister(object);
	(void)ipcbus_policy_remove(path);
	static const kobject_bus_method admin_methods[]={
		{.name="Act",.call=noop,.mode=IPCBUS_ADMIN_ONLY|0555},
	};
	static const kobject_bus_desc admin_desc={
		.methods=admin_methods,.nmethods=ARRAY_SIZE(admin_methods),
	};
	object=NULL;
	r=kobject_bus_register("/kernel/test/default-admin-object",&admin_desc,NULL,&object);
	check(!r,"role flags are removed before publishing an admin method mode");
	if(!r)kobject_bus_unregister(object);
}

static void service_permissions(void){
	ipcbus_perm method={.uid=993,.gid=993,.mode=0500};
	perm_cred manager={.uid=0,.gid=0,.caps=1ULL<<NS_CAP_DAC_OVERRIDE};

	security_subject_capture(NULL,&manager.security);
	check(ipcbus_perm_allows_locked(&method,&manager,PERM_EXEC),
		"DAC_OVERRIDE reaches a service-owned executable method");
	manager.caps=0;
	check(!ipcbus_perm_allows_locked(&method,&manager,PERM_EXEC),
		"uid zero alone cannot execute another owner's method");
	manager.caps=1ULL<<NS_CAP_IPC_OWNER;
	check(ipcbus_perm_allows_locked(&method,&manager,PERM_EXEC),
		"IPC_OWNER overrides method execution mode bits");
	manager.caps=1ULL<<NS_CAP_DAC_OVERRIDE;
	method.mode=0400;
	check(!ipcbus_perm_allows_locked(&method,&manager,PERM_EXEC),
		"DAC_OVERRIDE cannot execute with every execute bit revoked");
	method.mode=0500;
	method.owner_bus=17;
	manager.bus=18;
	check(!ipcbus_perm_allows_locked(&method,&manager,PERM_EXEC),
		"DAC_OVERRIDE cannot cross a method's owner bus fence");
}

static void numa_permissions(void){
	const char*names[]={"Snapshot","ListPage","Describe"};
	perm_cred user={.uid=1000,.gid=1000};
	perm_cred root={.caps=NS_CAP_FULL};
	security_subject_capture(NULL,&user.security);
	root.security=user.security;
	(void)ipcbus_namespace_prepare("/kernel/numa");
	for(size_t i=0;i<ARRAY_SIZE(names);i++){
		ipcbus_method*method=NULL;
		int r=ipcbus_call_lookup("/kernel/numa",names[i],&user,&method);
		check(!r,"NUMA introspection admits an application UID");
		if(method){
			uint8_t*reply=malloc(65536);
			ipcbus_writer request;
			const void*data=NULL;
			size_t length=0;
			ipcbus_writer_init(&request,NULL,0);
			ipcbus_write_map_begin(&request);
			ipcbus_write_map_end(&request);
			(void)ipcbus_writer_finish(&request,&data,&length);
			ipcbus_kcall call={.cred=&user,.who={.uid=1000},.kreply=reply,.cap=65536,
				.req=data,.req_len=length};
			int32_t status=-1;
			check(method->perm.mode==0555&&method->perm.gid==0,
				"NUMA publishes executable root-group introspection");
			r=reply?ipcbus_kmethod_invoke(method,&call,&status):ENOMEM;
			if(r||status)log_error("NUMA %s invoke error %d status %d",names[i],r,status);
			check(!r&&!status,"NUMA introspection actually answers");
			ipcbus_kcall_reply_discard(&call);
			ipcbus_writer_fini(&request);
			free(reply);
			ipcbus_method_put(method);
		}
		method=NULL;
		r=ipcbus_call_lookup("/kernel/numa",names[i],&root,&method);
		check(!r,"NUMA introspection admits privileged root");
		if(method)ipcbus_method_put(method);
	}
}

static void delayed_permissions(void){
	task*self=task_current();
	mm_struct*saved_mm=self->mm,*mm=mm_new();
	uid_t uid=self->euid;
	gid_t gid=self->egid;
	uint64_t caps=self->cap_effective;
	uint32_t ngroups=self->ngroups;
	gid_t groups[TASK_NGROUPS];
	memcpy(groups,self->groups,sizeof(groups));
	if(!mm){check(false,"allocate delayed authorization fixture");return;}
	self->mm=mm;
	for(unsigned kind=0;kind<3;kind++){
		const char*path="/ktest/default-delayed";
		ipcbus_conn*conn=NULL;
		ipcbus_sub*monitor=NULL,*activator=NULL;
		ipcbus_method*holder=NULL,*queued=NULL,*unused=NULL;
		ipcbus_entry*entry=NULL;
		int error=0;
		self->euid=1000;self->egid=1000;self->ngroups=kind==2?1:0;
		self->groups[0]=50;
		self->cap_effective = kind == 0 ? 1ULL << NS_CAP_SYS_ADMIN : 0;
		(void)ipcbus_policy_set(path,kind==1?1000:2000,kind==2?50:-1);
		conn=ipcbus_conn_new(IPCBUS_POOL_MIN,false,&error);
		if(!conn)goto out;
		error=ipcbus_sub_create_prefix(conn,NULL,IPCBUS_SUB_MONITOR,0,path,1,&monitor);
		if(!error)error=ipcbus_sub_create_prefix(conn,NULL,IPCBUS_SUB_ACTIVATOR,0,path,2,&activator);
		if(!error)error=ipcbus_method_create(conn,NULL,path,"Act",0,0,0700,0,NULL,NULL,&holder);
		if(!error)error=ipcbus_method_create(conn,NULL,path,"Act",0,IPCBUS_REG_QUEUE,0700,0,NULL,NULL,&queued);
		if(!error)error=ipcbus_entry_get(IPCBUS_KIND_METHOD,path,"Observed",true,&entry);
		if(error)goto out;
		ipcbus_msg msg={.type=IPCBUS_MSG_CALL};
		ipcbus_monitor(entry,&msg,NULL);
		check(monitor->queued==1,"a live authorized monitor receives a message");
		int activated=ipcbus_activate(path,"BeforeDrop",100,&unused);
		check(activated==ETIMEDOUT&&activator->queued==1,
			"a live authorized activator is selected");
		if(kind==0)self->cap_effective=0;
		else if(kind==1)self->euid=1001;
		else self->ngroups=0;
		ipcbus_monitor(entry,&msg,NULL);
		check(monitor->queued==1,"monitor stops after capability, UID or group revocation");
		struct ipcbus_recv_ent received[8];
		ipcbus_recv_batch batch;
		size_t count=0;
		int recv=ipcbus_conn_recv(conn,NULL,0,received,ARRAY_SIZE(received),0,0,&count,&batch);
		check(!recv&&!count,"recv rejects monitor and activation messages queued before revocation");
		ipcbus_conn_recv_finish(&batch,false);
		error=ipcbus_activate(path,"Missing",1,&unused);
		if (error != ENOENT)
			log_error("revoked activator %u returned %d", kind, error);
		check(error==ENOENT,"a downgraded activator is not selected");
		if(unused)ipcbus_method_put(unused);
		error=0;
		ipcbus_method_destroy(holder);holder=NULL;
		check(!ipcbus_method_owns(queued),"a downgraded waiter cannot acquire a method name");
		ipcbus_kchannel*events=NULL;
		ipcbus_sub*ordinary=NULL;
		error=ipcbus_kchannel_create(path,"CurrentEvents",&events);
		if(!error)error=ipcbus_sub_create(conn,NULL,IPCBUS_KIND_CHANNEL,path,"CurrentEvents",3,&ordinary);
		check(!error,"current credentials may establish an ordinary public subscription after downgrade");
		if(ordinary)ipcbus_sub_destroy(ordinary);
		if(events)ipcbus_kchannel_destroy(events);
out:
		check(!error,"prepare delayed authorization objects");
		if(entry)ipcbus_entry_put(entry);
		if(queued)ipcbus_method_destroy(queued);
		if(holder)ipcbus_method_destroy(holder);
		if(activator)ipcbus_sub_destroy(activator);
		if(monitor)ipcbus_sub_destroy(monitor);
		if(conn){ipcbus_conn_shutdown(conn);ipcbus_conn_put(conn);}
		(void)ipcbus_policy_remove(path);
	}
	self->mm=saved_mm;self->euid=uid;self->egid=gid;
	self->cap_effective=caps;self->ngroups=ngroups;
	memcpy(self->groups,groups,sizeof(groups));
	mm_unref(mm);
}

static void kernel_monitor_permissions(void){
	task*self=task_current();
	mm_struct*saved_mm=self->mm,*mm=mm_new();
	uid_t uid=self->euid;
	gid_t gid=self->egid;
	uint64_t caps=self->cap_effective;
	ipcbus_entry*entry=NULL,*method=NULL;
	const char*path="/kernel/test/default-hidden";
	bool delegated=false;
	int error=ENOMEM;
	if(!mm)goto out;
	self->mm=mm;self->euid=1000;self->egid=1000;
	error=ipcbus_entry_get(IPCBUS_KIND_CHANNEL,path,"Events",true,&entry);
	if(!error)error=ipcbus_entry_get(IPCBUS_KIND_METHOD,path,"Act",true,&method);
	if(error)goto out;
	if((error=ipcbus_policy_set("/",1000,-1)))goto out;
	delegated=true;
	for(unsigned later=0;later<2;later++){
		ipcbus_conn*conn=NULL,*trusted=NULL;
		ipcbus_sub*monitor=NULL,*kernel=NULL;
		self->cap_effective=later?0:1ULL<<NS_CAP_IPC_OWNER;
		check(ipcbus_policy_may_monitor("/"),"a userspace root monitor has an explicit grant or capability");
		conn=ipcbus_conn_new(IPCBUS_POOL_MIN,false,&error);
		trusted=ipcbus_conn_new(IPCBUS_POOL_MIN,true,&error);
		if(!conn||!trusted){error=ENOMEM;goto monitors_out;}
		error=ipcbus_sub_create_prefix(conn,NULL,IPCBUS_SUB_MONITOR,0,"/",1,&monitor);
		if(!error)error=ipcbus_sub_create_prefix(trusted,NULL,IPCBUS_SUB_MONITOR,0,"/",2,&kernel);
		if(error)goto monitors_out;
		self->cap_effective=1ULL<<NS_CAP_IPC_OWNER;
		check(!ipcbus_sub_may_see(monitor,path),"a root monitor cannot see /kernel before or after acquiring IPC_OWNER");
		check(ipcbus_sub_may_see(kernel,path),"kernel connections keep their trusted monitoring path");
		const uint16_t types[]={IPCBUS_MSG_EVENT,IPCBUS_MSG_CALL,IPCBUS_MSG_REPLY};
		for(size_t i=0;i<ARRAY_SIZE(types);i++){
			ipcbus_msg msg={.type=types[i]};
			if(i==0)error=ipcbus_entry_send(entry,&msg,IPCBUS_SEND_SUBS,NULL);
			else ipcbus_monitor(method,&msg,NULL);
			check(!error&&!monitor->queued,"monitor / receives no kernel EVENT, CALL or REPLY");
		}
		struct ipcbus_recv_ent received[8];
		ipcbus_recv_batch batch;
		size_t count=0;
		error=ipcbus_conn_recv(conn,NULL,0,received,ARRAY_SIZE(received),0,0,&count,&batch);
		check((!error||error==EAGAIN)&&!count,"no kernel monitor message reaches a userspace receiver");
		ipcbus_conn_recv_finish(&batch,false);
		error=ipcbus_conn_recv(trusted,NULL,0,received,ARRAY_SIZE(received),0,0,&count,&batch);
		check(!error&&count==ARRAY_SIZE(types),"a trusted kernel receiver gets each monitored message");
		ipcbus_conn_recv_finish(&batch,false);
monitors_out:
		check(!error,"prepare broad monitor authorization fixture");
		if(kernel)ipcbus_sub_destroy(kernel);
		if(monitor)ipcbus_sub_destroy(monitor);
		if(trusted){ipcbus_conn_shutdown(trusted);ipcbus_conn_put(trusted);}
		if(conn){ipcbus_conn_shutdown(conn);ipcbus_conn_put(conn);}
	}
	/* Exercise recv independently of registration and fanout. */
	for(unsigned mode=IPCBUS_SUB_MONITOR;mode<=IPCBUS_SUB_ACTIVATOR;mode++)for(unsigned kernel=0;kernel<2;kernel++){
		ipcbus_conn*conn=ipcbus_conn_new(IPCBUS_POOL_MIN,kernel,&error);
		ipcbus_sub*sub=NULL;
		ipcbus_desc*desc=NULL;
		uint32_t offset=0,size=0;
		if(!conn){error=ENOMEM;goto records_out;}
		error=ipcbus_sub_create_prefix(conn,NULL,mode,0,path,3,&sub);
		if(error)goto records_out;
		ipcbus_msg msg={.type=IPCBUS_MSG_CALL,.about=method};
		spinlock_lock(&conn->lock);
		error=ipcbus_conn_reserve_locked(conn,&msg,&desc);
		if(!error){
			error=ipcbus_conn_fill(conn,desc,&msg,NULL);
			desc->sub=sub;sub->queued++;desc->state=IPCBUS_DESC_QUEUED;
			offset=desc->off;size=desc->size;
			ipcbus_conn_queue_locked(conn,&desc->q);
			ipcbus_subctl*control=&sub->ctl[0];
			control->bits=IPCBUS_SUBCTL_LOST;control->lost=1;
			ipcbus_conn_queue_locked(conn,&control->q);
		}
		spinlock_unlock(&conn->lock);
		if(error)goto records_out;
		struct ipcbus_recv_ent received[8];
		ipcbus_recv_batch batch;
		size_t count=0;
		error=ipcbus_conn_recv(conn,NULL,0,received,ARRAY_SIZE(received),0,0,&count,&batch);
		check(!error&&count==(kernel?2U:0U),"queued descriptors and control records share the reserved-prefix fence");
		if(!kernel){
			bool zero=true;
			for(uint32_t i=0;i<size;i++)if(conn->pool.base[offset+i])zero=false;
			check(zero,"a rejected kernel-path descriptor leaves no pool bytes");
		}
		ipcbus_conn_recv_finish(&batch,false);
records_out:
		check(!error,"prepare queued monitor or activator fixture");
		if(sub)ipcbus_sub_destroy(sub);
		if(conn){ipcbus_conn_shutdown(conn);ipcbus_conn_put(conn);}
	}
out:
	check(!error,"prepare reserved-kernel monitoring fixture");
	if(method)ipcbus_entry_put(method);
	if(entry)ipcbus_entry_put(entry);
	if(delegated)(void)ipcbus_policy_remove("/");
	self->mm=saved_mm;self->euid=uid;self->egid=gid;self->cap_effective=caps;
	if(mm)mm_unref(mm);
}

static void pool_permissions(void){
	task*self=task_current();
	mm_struct*saved=self->mm,*mm=mm_new(),*child=NULL;
	uid_t uid=self->euid;
	gid_t gid=self->egid;
	uint64_t caps=self->cap_effective;
	ipcbus_conn*conn=NULL;
	int r=ENOMEM;
	if(!mm)goto out;
	self->mm=mm;self->euid=1000;self->egid=1000;
	self->cap_effective=1ULL<<NS_CAP_IPC_OWNER;
	conn=ipcbus_conn_new(IPCBUS_POOL_MIN,false,&r);
	if(!conn)goto out;
	file bus={.private=conn};
	const uintn_t address=0x53000000;
	r=ipcbus_bus_ops.map_user(&bus,mm,address,0,PAGE_SIZE,VM_READ,VM_SHARED|VM_FIXED);
	check(!r,"the authorized creator maps its pool");
	if(r)goto out;
	child=mm_clone(mm);
	uint8_t byte;
	check(child&&mm_copy_from_user(child,&byte,address,1)==EFAULT,
		"a forked address space cannot inherit a bus pool");
	self->cap_effective=0;
	check(ipcbus_bus_ops.map_user(&bus,mm,address+PAGE_SIZE,0,PAGE_SIZE,VM_READ,VM_SHARED|VM_FIXED)==EACCES,
		"a capability downgrade cannot remap an inherited bus descriptor");
	self->cap_effective=1ULL<<NS_CAP_IPC_OWNER;self->euid=1001;
	check(ipcbus_bus_ops.map_user(&bus,mm,address+PAGE_SIZE,0,PAGE_SIZE,VM_READ,VM_SHARED|VM_FIXED)==EACCES,
		"another UID cannot import a privileged bus pool");
out:
	if(conn){ipcbus_conn_shutdown(conn);ipcbus_conn_put(conn);}
	if(child)mm_unref(child);
	self->mm=saved;self->euid=uid;self->egid=gid;self->cap_effective=caps;
	if(mm)mm_unref(mm);
}

static void orphan_permissions(void){
	task*self=task_current();
	mm_struct*saved=self->mm,*mm=mm_new();
	uid_t uid=self->euid;
	gid_t gid=self->egid;
	uint64_t caps=self->cap_effective;
	ipcbus_conn*old=NULL,*next=NULL;
	ipcbus_property*property=NULL,*taken=NULL;
	ipcbus_pvalue*value=NULL;
	const char*path="/ktest/default-orphan";
	int r=ENOMEM;
	if(!mm)goto out;
	self->mm=mm;self->euid=1000;self->egid=1000;self->cap_effective=0;
	(void)ipcbus_policy_set(path,1000,-1);
	old=ipcbus_conn_new(IPCBUS_POOL_MIN,false,&r);
	ipcbus_src empty={0};
	ipcbus_sender who={0};
	if(!old||(r=ipcbus_pvalue_new(&empty,&who,&value)))goto out;
	r=ipcbus_property_create(old,NULL,path,"State",0,IPCBUS_PROP_PERSISTENT,0444,value,NULL,NULL,&property);
	if(r)goto out;
	ipcbus_property_release(property);property=NULL;
	ipcbus_conn_shutdown(old);ipcbus_conn_put(old);old=NULL;
	(void)ipcbus_policy_set(path,1001,-1);
	self->euid=1001;self->egid=1001;
	next=ipcbus_conn_new(IPCBUS_POOL_MIN,false,&r);
	if(!next||(r=ipcbus_pvalue_new(&empty,&who,&value)))goto out;
	r=ipcbus_property_create(next,NULL,path,"State",0,0,0444,value,NULL,NULL,&taken);
	check(!r,"the current prefix owner may take over an orphan property");
out:
	if(taken)ipcbus_property_destroy(taken);
	else{
		ipcbus_property*orphan=NULL;
		if(!ipcbus_property_lookup(path,"State",NULL,0,&orphan,NULL)){
			ipcbus_property_destroy(orphan);
			ipcbus_property_put(orphan);
		}
	}
	if(property)ipcbus_property_destroy(property);
	if(old){ipcbus_conn_shutdown(old);ipcbus_conn_put(old);}
	if(next){ipcbus_conn_shutdown(next);ipcbus_conn_put(next);}
	(void)ipcbus_policy_remove(path);
	self->mm=saved;self->euid=uid;self->egid=gid;self->cap_effective=caps;
	if(mm)mm_unref(mm);
}

static int default_mode_selftest(void){
	ipcbus_kmethod*method=NULL;
	perm_cred outsider={.uid=1000,.gid=1000};
	passed=failed=0;
	check(!ipcbus_kmethod_create("/kernel/test/default-mode","Act",noop,NULL,&method),
		"create a method with the kernel default");
	if(method){
		check(method->perm.mode==0700&&method->perm.gid==0,"kernel methods default to root group and mode 0700");
		check(!ipcbus_perm_allows(method->entry,&method->perm,&outsider,PERM_EXEC),
			"default method rejects an unrelated user");
		ipcbus_kmethod_destroy(method);
	}
	group_permissions();
	service_permissions();
	numa_permissions();
	delayed_permissions();
	kernel_monitor_permissions();
	pool_permissions();
	orphan_permissions();
	registration_denial();
	prefix_denials();
	method_permissions();
	log_info("ipcbus default self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(ipcbus_default,"ipcbus-default",
	"private defaults and published method access",default_mode_selftest,SELFTEST_DEFAULT);
