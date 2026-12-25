/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "ipcbus-objects-test"
#include<defines.h>
#include<errno.h>
#include<sys/types.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<kernel/core/driver.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/system-state.h>
#include<kernel/core/of.h>
#include<kernel/core/sysrq.h>
#include<kernel/core/reboot.h>
#include<kernel/time/timer.h>
#include<kernel/core/cmdline.h>
#include<kernel/crypt/hash.h>
#include<kernel/firmware/acpi-set.h>
#include<kernel/firmware/table.h>
#include<kernel/fs/filesystem.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/ipc/uevent.h>
#include<kernel/connections/gpio.h>
#include<kernel/connections/i2c.h>
#include<linux/i2c-dev.h>
#include<kernel/storage/block.h>
#include<kernel/storage/block-registry.h>
#include<kernel/storage/mtd.h>
#include<kernel/task/fd.h>
#include<linux/loop.h>
#include<install/block-target.h>
#include<kernel/mm/page.h>
#include<kernel/mm/hotplug.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/shmem.h>
#include<kernel/mm/lmk.h>
#include<kernel/mm/vma.h>
#ifdef CONFIG_SELFTEST
extern unsigned system_app_reclaim_test_refreshes(void);
#endif
#include<kernel/ns/capable.h>
#include<kernel/ns/nsproxy.h>
#include<kernel/ns/pid.h>
#include<kernel/usb/usb.h>
#include"../../drivers/storage/block/block-inventory-private.h"
#include"../../fs/sysfs/sysfs-private.h"
/* Match the writer-access step performed by file_open for anonymous shmem. */
extern int file_write_access_track(file*fo);
extern void file_write_access_drop(file*fo);
/* The loop object test has a helper with the same name as the driver's
 * publication callback, so keep this ABI query declaration local. */
#define LOOP_LIMIT 16U
struct loop_backing_info{
	bool configured;
	uint64_t offset_bytes;
	uint64_t size_limit_bytes;
	bool read_only;
	bool autoclear;
	bool partscan;
	bool direct_io;
	bool private_copy;
	unsigned logical_block_bytes;
};
struct loop_device_config{
	file*backing;
	uint64_t offset_bytes;
	uint64_t size_limit_bytes;
	bool read_only;
	bool autoclear;
	bool partscan;
	bool direct_io;
	bool private_copy;
	unsigned logical_block_bytes;
	char file_name[LO_NAME_SIZE];
};
extern int loop_backing_info(const char*name,struct loop_backing_info*out);
extern int loop_detach(const char*name);
extern int loop_configure(const struct loop_device_config*config,
	char*name,size_t name_size);
extern int loop_configure_slot(unsigned index,const struct loop_device_config*config,
	char*name,size_t name_size);
extern void loop_set_detach_test_hook(void(*hook)(gendisk*disk,void*private),void*private);
extern void loop_set_open_test_hook(void(*hook)(gendisk*disk,void*private),void*private);
extern void loop_set_remove_test_hook(void(*hook)(gendisk*disk,void*private),void*private);
extern void loop_set_sysfs_read_test_hook(void(*hook)(gendisk*disk,void*private),void*private);
extern void blk_rescan_test_set_hook(void(*hook)(gendisk*disk,void*private),void*private);
#include"../../firmware/acpi/object-private.h"
#if defined(__aarch64__)
#include"../../kexec/linux/linux-private.h"
#endif
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include<kernel/tests/selftest.h>
#include<kernel/tests/ipcbus-wait.h>
#include<kernel/tests/system-memory.h>
#include"../../ipc/ipcbus/ipcbus-private.h"
#include "../../network/ipcbus/network-bus.h"
#include"../../drivers/base/bus-private.h"
#include"../../kernel/log/log-private.h"
#include"../../mm/page_alloc/page-allocator-private.h"
#include<kernel/mm/page-range.h>

extern void log_test_fill_records(size_t count,size_t bytes);
extern void blk_disk_test_set_post_reserve_hook(void(*hook)(gendisk*,void*),void*private);
extern void blk_disk_test_set_close_hook(void(*hook)(gendisk*,void*),void*private);
extern void block_objects_test_pause(bool pause);

#include"../../fs/procfs/procfs/procfs-private.h"
#include"usb-selftest/usb-selftest-private.h"
#include"../../uefi/domain/domain-private.h"
#include"../../uefi/providers/boot-media.h"
extern void task_objects_test_set_mm_hook(void(*hook)(void*),void*priv);
extern void task_objects_test_set_cmdline_hook(void(*hook)(void*),void*priv);
extern void task_objects_test_set_maps_hook(void(*hook)(void*),void*priv);
extern unsigned task_maps_rows_outstanding(void);
#undef passed
#undef failed
#undef check

static unsigned passed,failed;
static bool loop_remove_open_failed;
static uint64_t reply[131072];
static size_t reply_len;

static int loop_test_empty_sysfs_read(void*context,uint64_t offset,
	void*buffer,size_t length,size_t*done){
	(void)context;(void)offset;(void)buffer;(void)length;
	*done=0;
	return 0;
}

static bool check(bool good,const char*message){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",message);}
	return good;
}

static int identity_method_ctx_caps(uid_t uid, uint64_t caps, const char *path,
	const char *name, const void *request, size_t request_len,
	file *const *files, size_t nfiles, const ipcbus_kread *read,
	size_t *reply_len);
static int identity_method_lookup_caps(uid_t uid, uint64_t caps, const char *path,
	const char *name, const void *request, size_t request_len,
	file *const *files, size_t nfiles, const ipcbus_kread *read,
	size_t *reply_len);

static int trust_read(ipcbus_writer*w,const ipcbus_kread*read,void*data,unsigned id){
	(void)data;
	(void)id;
	return ipcbus_write_int(w,read?read->uid:0);
}

static int trust_act(ipcbus_kcall*call,void*data){
	(void)call;
	(void)data;
	return 0;
}

static int call(const char*path,const char*name,const void*request,size_t request_len){
	int status=0;
	int r=selftest_wait_call(NULL,path,name,request,request_len,reply,sizeof(reply),&reply_len,&status,0);
	return r?:status<0?-status:0;
}

static int list_mode(const char*path,const char*name,unsigned kind,unsigned*mode){
	ipcbus_writer w;
	const void*data;
	size_t len;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"prefix");ipcbus_write_string(&w,path);
	ipcbus_write_map_end(&w);
	int r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=call("/bus","List",data,len);
	ipcbus_writer_fini(&w);
	if(r)return r;
	ipcbus_view rows=ipcbus_view_root(reply,reply_len,NULL);
	for(size_t i=0;i<ipcbus_view_count(rows);i++){
		ipcbus_view row=ipcbus_view_at(rows,i);
		const char*row_path=ipcbus_view_string(ipcbus_view_get(row,"path"),NULL);
		const char*row_name=ipcbus_view_string(ipcbus_view_get(row,"name"),NULL);
		int64_t row_kind,row_mode;
		if(!row_path||!row_name||strcmp(row_path,path)||strcmp(row_name,name))continue;
		if(!ipcbus_view_int(ipcbus_view_get(row,"kind"),&row_kind)||
			!ipcbus_view_int(ipcbus_view_get(row,"mode"),&row_mode))return EBADMSG;
		if((unsigned)row_kind!=kind)return ENOENT;
		*mode=(unsigned)row_mode;
		return 0;
	}
	return ENOENT;
}
static void drain(ipcbus_kconn*conn){
	struct ipcbus_recv_ent ent;
	size_t got;
	while(!ipcbus_kconn_recv(conn,NULL,0,&ent,1,0,&got)&&got){
		if(ent.off!=IPCBUS_OFF_NONE)
			(void)ipcbus_kconn_recv(conn,&ent.handle,1,NULL,0,0,&got);
	}
}

static int recv_changed(ipcbus_kconn*conn,int64_t*want,int timeout_ms){
	struct ipcbus_recv_ent ent;
	size_t got;
	int r=0;
	for(unsigned i=0;i<16;i++){
		if((r=ipcbus_kconn_recv(conn,NULL,0,&ent,1,timeout_ms,&got))||!got)break;
		if(ent.type==IPCBUS_MSG_CHANGED&&ipcbus_view_int(ipcbus_kconn_value(conn,&ent),want))r=0;
		else r=EAGAIN;
		if(ent.off!=IPCBUS_OFF_NONE)
			(void)ipcbus_kconn_recv(conn,&ent.handle,1,NULL,0,0,&got);
		if(!r)break;
	}
	return r;
}

/*
 * Invoke a kernel method the way a kernel caller does, and give back the
 * descriptors its answer carried: this caller has no table to install them
 * in, so none of them outlive the call.
 */
static int kmethod_invoke(ipcbus_method*m,ipcbus_kcall*kc,int32_t*status){
	int r=ipcbus_kmethod_invoke(m,kc,status);
	if(kc->stage==IPCBUS_REPLY_STAGED)ipcbus_kcall_reply_discard(kc);
	if(kc->reply_nfiles){
		ipcbus_files_put(kc->reply_files,kc->reply_nfiles);
		kc->reply_nfiles=0;
	}
	return r;
}

static __attribute__((noinline)) int properties_uid(const char*path,const ipcbus_kread*read,int64_t*uid){
	ipcbus_writer w;
	const void*data;
	size_t len;
	ipcbus_method*m=NULL;
	perm_cred cred;
	ipcbus_kcall kc;
	int32_t status=0;
	perm_cred_current(&cred);
	cred.uid=read->uid;cred.gid=read->gid;cred.ngroups=read->ngroups;
	cred.caps=read->uid?0:NS_CAP_FULL;
	memcpy(cred.groups,read->groups,read->ngroups*sizeof(read->groups[0]));
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"path");ipcbus_write_string(&w,path);
	ipcbus_write_map_end(&w);
	int r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_call_lookup("/bus","Properties",&cred,&m);
	if(!r){
		kc=(ipcbus_kcall){.req=data,.req_len=len,.kreply=reply,.cap=sizeof(reply),.cred=&cred,.read=read};
		r=kmethod_invoke(m,&kc,&status);
		ipcbus_method_put(m);
	}
	ipcbus_writer_fini(&w);
	if(!r&&status>=0){
		ipcbus_view root=ipcbus_view_root(reply,kc.reply_len,NULL);
		r=ipcbus_view_int(ipcbus_view_get(root,"Owner"),uid)?0:EBADMSG;
	}
	return r;
}

static void trust_tests(void){
	static const kobject_bus_property props[]={
		{.name="Owner",.type=IPCBUS_TYPE_INTEGER,.lazy=true,.get_cred=trust_read},
	};
	static const kobject_bus_method methods[]={
		{.name="Act",.call=trust_act,.mode=0555},
		{.name="ListPage",.call=trust_act,.mode=0555},
		{.name="Snapshot",.call=trust_act,.mode=0555},
		{.name="RootAct",.call=trust_act},
	};
	static const kobject_bus_desc desc={
		.properties=props,.nproperties=ARRAY_SIZE(props),
		.methods=methods,.nmethods=ARRAY_SIZE(methods),.changed_mode=0400,
	};
	kobject_bus*bus=NULL;
	ipcbus_kconn*c1=NULL,*c2=NULL,*c3=NULL,*c4=NULL,*c5=NULL;
	ipcbus_ksub*sub1=NULL,*sub2=NULL,*prefix1=NULL,*prefix2=NULL,*prefix3=NULL;
	ipcbus_entry*entry=NULL;
	ipcbus_writer w;
	unsigned mode=0;
	check(ipcbus_kernel_name("/kernel")&&ipcbus_kernel_name("/kernel/device/kbus-trust")&&
		!ipcbus_kernel_name("/kernelx"),"kernel prefix matches only complete path components");
	task*self=task_current();
	mm_struct*probe_mm=mm_new();
	if(check(self&&probe_mm,"prepare a userspace policy probe")){
		mm_struct*saved_mm=self->mm;
		uid_t saved_euid=self->euid;
		uint8_t saved_role=self->aux_role;
		uint64_t saved_caps=self->cap_effective;
		self->mm=probe_mm;
		self->euid = 0;
		self->cap_effective = 0;
		check(!log_access_root(),
		      "root without CAP_SYSLOG cannot access the kernel log");
		ipcbus_charge charge;
		int charge_result = ipcbus_name_charge(true, "/test/rootcaps-quota", &charge);

		check(!charge_result &&
			ipcbus_charge_grow(&charge, IPCBUS_ENTRIES_UID_MAX+1) == EDQUOT,
			"UID zero without CAP_SYS_RESOURCE is charged for IPC names");
		if (!charge_result)
			ipcbus_name_uncharge(&charge);
		self->euid = 1234;
		self->cap_effective = 1ULL << NS_CAP_SYSLOG;
		check(log_access_root(),
		      "non-root CAP_SYSLOG can access the kernel log");
		self->euid=1234;
		self->aux_role=AUX_ROLE_NONE;
		check(!ipcbus_policy_allows("/kernel/device/late")&&
			!ipcbus_policy_allows("/kernel/driver/late")&&!ipcbus_policy_allows("/kernelx/late"),
			"userspace without a grant cannot claim a name");
		self->cap_effective|=1ULL<<NS_CAP_SYS_ADMIN;
		check(!ipcbus_policy_allows("/kernel/device/late")&&
			!ipcbus_policy_allows("/kernel/driver/late")&&ipcbus_policy_allows("/kernelx/late"),
			"userspace cannot squat on reserved names before lazy publication");
		self->cap_effective=1ULL<<NS_CAP_SYSLOG;
		check(!ipcbus_policy_may_activate("/desktop/wm"),
			"an ordinary caller cannot start a service under another owner's prefix");
		self->aux_role=AUX_ROLE_MANAGER;
		check(ipcbus_policy_may_activate("/desktop/wm")&&
			!ipcbus_policy_may_activate("/kernel/device/late"),
			"the manager can register declared user activators but not kernel prefixes");
		self->euid=0;
		self->cap_effective=NS_CAP_FULL;
		check(!ipcbus_policy_allows("/kernel/device/root"),
			"host root cannot publish under a kernel-reserved name");
		self->mm=saved_mm;
		self->euid=saved_euid;
		self->aux_role=saved_role;
		self->cap_effective=saved_caps;
	}
	mm_unref(probe_mm);
	check(!kobject_bus_register("/kernel/test/ipcbus-trust",&desc,NULL,&bus),"register a restricted object");
	if(bus){
		ipcbus_kread ctx={.uid=1234,.gid=2345,.pid=42,.tgid=42,.ngroups=1,.groups={3456}};
		ipcbus_writer_init(&w,NULL,0);
		check(!kobject_bus_read(bus,0,&ctx,&w),"read a property as its caller") ;
		int64_t got;
		const void*data;
		size_t len;
		check(!ipcbus_writer_finish(&w,&data,&len)&&
			ipcbus_view_int(ipcbus_view_root(data,len,NULL),&got)&&got==1234,
			"lazy property receives the caller identity, not the worker's");
		ipcbus_writer_fini(&w);
		check(!list_mode("/kernel/test/ipcbus-trust","Changed",IPCBUS_OBJ_CHANNEL,&mode)&&
			mode==0400,"restricted Changed channel is root-only from creation");
		check(!list_mode("/kernel/test/ipcbus-trust","Owner",IPCBUS_OBJ_PROPERTY,&mode)&&
			mode==0444,"public property mode is set at creation");
		check(!list_mode("/kernel/test/ipcbus-trust","Act",IPCBUS_OBJ_METHOD,&mode)&&
			mode==0555,"explicit read method mode is published unchanged");
		check(!list_mode("/kernel/test/ipcbus-trust","ListPage",IPCBUS_OBJ_METHOD,&mode)&&
			mode==0555,"ListPage publishes execute permission for lookup callers");
		check(!list_mode("/kernel/test/ipcbus-trust","Snapshot",IPCBUS_OBJ_METHOD,&mode)&&
			mode==0555,"Snapshot publishes execute permission for lookup callers");
		check(!list_mode("/kernel/test/ipcbus-trust","RootAct",IPCBUS_OBJ_METHOD,&mode)&&
			mode==0600,"an unspecified method starts root-only");
		{
			size_t response_length=0;
			check(!identity_method_lookup_caps(0,NS_CAP_FULL,"/kernel/test/ipcbus-trust",
				"ListPage",NULL,0,NULL,0,NULL,&response_length)&&
				!identity_method_lookup_caps(0,NS_CAP_FULL,"/kernel/test/ipcbus-trust",
					"Snapshot",NULL,0,NULL,0,NULL,&response_length),
				"full-cap root can look up read methods");
			check(!identity_method_lookup_caps(1234,0,"/kernel/test/ipcbus-trust",
				"ListPage",NULL,0,NULL,0,NULL,&response_length)&&
				!identity_method_lookup_caps(1234,0,"/kernel/test/ipcbus-trust",
					"Snapshot",NULL,0,NULL,0,NULL,&response_length),
				"uid 1000 can look up read methods");
			check(identity_method_lookup_caps(0,0,"/kernel/test/ipcbus-trust","RootAct",
				NULL,0,NULL,0,NULL,&response_length)==EACCES&&
				identity_method_lookup_caps(1234,0,"/kernel/test/ipcbus-trust","RootAct",
					NULL,0,NULL,0,NULL,&response_length)==EACCES,
				"root without IPC capability and uid 1000 cannot look up an owner-only method");
			check(!identity_method_lookup_caps(0,NS_CAP_FULL,"/kernel/test/ipcbus-trust","RootAct",
				NULL,0,NULL,0,NULL,&response_length),
				"full-cap root can look up an owner-only method");
		}
		check(!ipcbus_entry_get(IPCBUS_KIND_PROPERTY,"/kernel/test/ipcbus-trust","Owner",false,&entry)&&
			entry&&entry->prop,"find the published property entry");
		if(entry&&entry->prop){
			perm_cred cred={.uid=0};
			perm_cred user={.uid=1234};
			security_subject_capture(task_current(),&cred.security);
			security_subject_capture(task_current(),&user.security);
			check(ipcbus_perm_change(entry,&entry->prop->perm,&cred,IPCBUS_PERM_MODE,0,0,0666,NULL,0)==EPERM,
				"userspace cannot change permissions on a kernel-owned object");
			cred.caps=NS_CAP_FULL;
			check(!ipcbus_policy_may_hold(entry,&user)&&!ipcbus_policy_may_hold(entry,&cred),
				"no user credential grants replacement of a kernel-owned name");
			check(!ipcbus_kconn_create(0,&c1)&&!ipcbus_kconn_create(0,&c2)&&
				!ipcbus_kconn_watch(c1,"/kernel/test/ipcbus-trust","Owner",1,&sub1)&&
				!ipcbus_kconn_watch(c2,"/kernel/test/ipcbus-trust","Owner",2,&sub2),
				"watch one caller-sensitive property from two callers");
			check(!ipcbus_kconn_create(0,&c3)&&!ipcbus_kconn_create(0,&c4)&&
				!ipcbus_kconn_create(0,&c5)&&
				!ipcbus_kconn_subscribe_ex(c5,"/kernel/test/ipcbus-trust",NULL,
					IPCBUS_REG_PREFIX|IPCBUS_REG_PROPERTY,5,&prefix3)&&
				!ipcbus_kconn_subscribe_ex(c3,"/kernel/test/ipcbus-trust",NULL,
					IPCBUS_REG_PREFIX|IPCBUS_REG_PROPERTY,3,&prefix1)&&
				!ipcbus_kconn_subscribe_ex(c4,"/kernel/test/ipcbus-trust",NULL,
					IPCBUS_REG_PREFIX|IPCBUS_REG_PROPERTY,4,&prefix2),
				"watch the same property through a prefix from two callers");
			if(c1&&c2&&sub1&&sub2&&c3&&c4&&c5&&prefix1&&prefix2&&prefix3){
				drain(c1);drain(c2);drain(c3);drain(c4);drain(c5);
				((ipcbus_sub*)sub1)->read_ctx.uid=1111;((ipcbus_sub*)sub1)->cred.uid=1111;
				((ipcbus_sub*)sub2)->read_ctx.uid=2222;((ipcbus_sub*)sub2)->cred.uid=2222;
				((ipcbus_sub*)prefix1)->read_ctx.uid=3333;((ipcbus_sub*)prefix1)->cred.uid=3333;
				((ipcbus_sub*)prefix2)->read_ctx.uid=4444;((ipcbus_sub*)prefix2)->cred.uid=4444;
				((ipcbus_sub*)prefix1)->cred.caps=((ipcbus_sub*)prefix2)->cred.caps=0;
				/* A third prefix watcher keeps IPC access through the revocation below. */
				((ipcbus_sub*)prefix3)->read_ctx.uid=5555;((ipcbus_sub*)prefix3)->cred.uid=5555;
				((ipcbus_sub*)prefix3)->cred.caps=1ULL<<NS_CAP_IPC_OWNER;
				check(!kobject_bus_update(bus,0),"publish a caller-sensitive change");
				int64_t a=0,b=0,c=0,d=0,e=0;
				check(!recv_changed(c5,&e,-1)&&e==5555,"the IPC owner prefix watcher gets its own value");
				check(!recv_changed(c1,&a,-1)&&a==1111,"first watcher gets its own value");
				check(!recv_changed(c2,&b,-1)&&b==2222,"second watcher does not reuse the first payload");
				check(!recv_changed(c3,&c,-1)&&c==3333,"first prefix watcher gets its own value");
				check(!recv_changed(c4,&d,-1)&&d==4444,"second prefix watcher gets its own value");
				int check_r=ipcbus_perm_change(entry,&entry->prop->perm,NULL,IPCBUS_PERM_MODE,0,0,0400,NULL,0);
				check(!check_r&&!kobject_bus_update(bus,0),"revoke property read access before a change");
				check(recv_changed(c1,&a,0)==EAGAIN&&recv_changed(c2,&b,0)==EAGAIN,
					"revoked watchers receive no refreshed value");
				check(recv_changed(c3,&c,0)==EAGAIN&&recv_changed(c4,&d,0)==EAGAIN,
					"revoked prefix watchers receive no refreshed value");
				check(!recv_changed(c5,&e,-1)&&e==5555,"CAP_IPC_OWNER still receives the revoked property");
				(void)ipcbus_perm_change(entry,&entry->prop->perm,NULL,IPCBUS_PERM_MODE,0,0,0444,NULL,0);
			}
			if(prefix1)ipcbus_ksub_destroy(prefix1);
			if(prefix2)ipcbus_ksub_destroy(prefix2);
			if(prefix3)ipcbus_ksub_destroy(prefix3);
			if(sub1)ipcbus_ksub_destroy(sub1);
			if(sub2)ipcbus_ksub_destroy(sub2);
			if(c1)ipcbus_kconn_destroy(c1);
			if(c2)ipcbus_kconn_destroy(c2);
			if(c3)ipcbus_kconn_destroy(c3);
			if(c4)ipcbus_kconn_destroy(c4);
			if(c5)ipcbus_kconn_destroy(c5);
			ipcbus_entry_put(entry);entry=NULL;
		}
		ipcbus_kread caller={.uid=4321,.gid=5432,.pid=42,.tgid=42,.ngroups=1,.groups={6543}};
		got=0;
		check(!properties_uid("/kernel/test/ipcbus-trust",&caller,&got)&&got==4321,
			"global Properties evaluates caller-sensitive values for its caller");
		kobject_bus_unregister(bus);
	}
}

#ifdef CONFIG_MODULES
static void module_capability_tests(void);
#endif
static void backend_capability_tests(void);

static void ipcbus_admin_capability_tests(void)
{
	ipcbus_entry *entry = NULL;
	ipcbus_perm permission = {.uid = 4321, .gid = 4321, .mode = 0600};
	perm_cred subject = {.uid = 0, .gid = 0, .caps = 1ULL<<NS_CAP_IPC_OWNER};
	static const uint32_t changes[] = {IPCBUS_PERM_MODE, IPCBUS_PERM_ACL,
		IPCBUS_PERM_OWNER, IPCBUS_PERM_GROUP};
	static const char *const messages[] = {
		"CAP_IPC_OWNER cannot change another owner's mode",
		"CAP_IPC_OWNER cannot change another owner's ACL",
		"CAP_IPC_OWNER cannot change another owner's UID",
		"CAP_IPC_OWNER cannot change another owner's GID",
	};
	int r = ipcbus_entry_get(IPCBUS_KIND_PROPERTY, "/test/rootcaps-admin",
		"Value", true, &entry);
	security_subject_capture(NULL,&subject.security);
	if (!check(!r, "create IPC administrative permission fixture"))
		return;
	for (size_t index = 0; index < ARRAY_SIZE(changes); index++)
		check(ipcbus_perm_change(entry, &permission, &subject, changes[index],
			5678, 5678, 0644, NULL, 0) == EPERM, messages[index]);
	permission.uid = 4321;
	subject.uid = 4321;
	check(ipcbus_perm_change(entry, &permission, &subject, IPCBUS_PERM_OWNER,
		5678, 4321, 0600, NULL, 0) == EPERM,
		"an owner with CAP_IPC_OWNER cannot give away an object");
	ipcbus_entry_put(entry);
	entry = NULL;
	r = ipcbus_entry_get(IPCBUS_KIND_METHOD, "/kernel/test/rootcaps",
		"Reserved", true, &entry);
	if (!check(!r, "create reserved IPC namespace fixture"))
		return;
	subject.caps = NS_CAP_FULL;
	check(!ipcbus_policy_may_hold(entry, &subject),
		"no capability may claim a kernel namespace method");
	check(!ipcbus_policy_may_see_path(entry->key, &subject),
		"no capability bypasses kernel namespace monitoring policy");
	check(ipcbus_policy_path_allowed(entry->key, true),
		"kernel callers may access the kernel namespace");
	ipcbus_entry_put(entry);
}

static void ipcbus_root_quota_tests(void)
{
	ipcbus_pool pool;
	ipcbus_desc *desc;
	int r = ipcbus_pool_init(&pool, IPCBUS_POOL_MIN);

	if (!check(!r, "prepare UID zero pool quota fixture"))
		return;
	desc = ipcbus_pool_alloc_locked(&pool, IPCBUS_ALIGN);
	if (check(desc != NULL, "allocate UID zero pool share")) {
		r = ipcbus_pool_share_locked(&pool, desc, 0);
		check(!r, "account a UID zero pool share");
		ipcbus_pool_free_locked(&pool, desc);
		check(pool.shares[0] == NULL, "release the UID zero pool share");
	}
	ipcbus_pool_fini(&pool);
}

static int ipcbus_trust_selftest(void){
	ipcbus_perm permission = { .uid = 2003, .gid = 2003, .mode = 0600 };
	perm_cred subject = { .uid = 0, .gid = 0 };
	security_subject_capture(NULL,&subject.security);
	passed=failed=0;
	check(!ipcbus_perm_allows_locked(&permission, &subject, PERM_READ),
	      "root without IPC capability follows object permissions");
	subject.caps = 1ULL << NS_CAP_DAC_OVERRIDE;
	check(!ipcbus_perm_allows_locked(&permission, &subject, PERM_READ),
	      "filesystem DAC capability does not bypass IPC permissions");
	subject.caps = 1ULL << NS_CAP_IPC_OWNER;
	check(ipcbus_perm_allows_locked(&permission, &subject, PERM_READ),
	      "IPC owner capability bypasses object permissions");
	check(ipcbus_perm_allows_locked(&permission, &subject, PERM_EXEC),
	      "IPC owner capability bypasses execute permission");
	check(ipcbus_files_charge(1234,IPCBUS_FILES_UID_MAX+1)==ETOOMANYREFS,
	      "non-root UIDs are subject to the in-flight descriptor quota");
	check(ipcbus_files_charge(0, IPCBUS_FILES_UID_MAX+1) == ETOOMANYREFS,
	      "UID zero does not bypass the in-flight descriptor quota");
	ipcbus_root_quota_tests();
	trust_tests();
	ipcbus_admin_capability_tests();
#ifdef CONFIG_MODULES
	module_capability_tests();
#endif
	backend_capability_tests();
	log_info("IPCBUS trust self test done: %u passed, %u failed",passed,failed);
	return failed?-1:0;
}

REGISTER_DRIVER_SELFTEST(ipcbus_trust,"ipcbus-trust","IPCBUS namespace and caller trust",ipcbus_trust_selftest,SELFTEST_DEFAULT);

static unsigned object_probes,object_removes;

static int object_probe(device*dev){
	(void)dev;
	object_probes++;
	return 0;
}

static int object_remove(device*dev){
	(void)dev;
	object_removes++;
	return 0;
}

static const driver object_driver={
	.id="ipcbus-object",.name="IPCBUS object fixture",.type=DRIVER_GENERIC,
	.probe=object_probe,.remove=object_remove,
};

static device*object_device_error(const char*id,device*parent,int*error){
	device*dev=device_create_by_driver(&object_driver);
	if(!dev){if(error)*error=errno;return NULL;}
	strlcpy(dev->id,id,sizeof(dev->id));
	int r=device_register(parent,dev);
	if(r){
		if(error)*error=r;
		free(dev);
		return NULL;
	}
	if(error)*error=0;
	return dev;
}

static device*object_device(const char*id,device*parent){
	return object_device_error(id,parent,NULL);
}

static void object_device_free(device*dev){
	if(!dev)return;
	if(!dev->bus_registered||!device_unregister(dev))free(dev);
}

static int identity_method_ctx_common(uid_t uid, uint64_t caps, unsigned role, const char *path,
	const char *name, const void *request, size_t request_len,
	file *const *files, size_t nfiles, const ipcbus_kread *read,
	size_t *reply_len, bool check_lookup)
{
	perm_cred cred = {.uid = uid, .caps = caps, .gid = 0, .role = role};
	ipcbus_method*method=NULL;
	ipcbus_kcall call;
	int32_t status=0;
	security_subject_capture(task_current(),&cred.security);
	int r=ipcbus_call_lookup(path,name,check_lookup?&cred:NULL,&method);
	if(r)return r;
	call=(ipcbus_kcall){.req=request,.req_len=request_len,.files=files,.nfiles=nfiles,
		.kreply=reply,.cap=sizeof(reply),.cred=&cred,.read=read};
	r=kmethod_invoke(method,&call,&status);
	ipcbus_method_put(method);
	if(r)return r;
	*reply_len=call.reply_len;
	return status<0?-status:0;
}

static int identity_method_ctx_caps(uid_t uid, uint64_t caps, const char *path,
	const char *name, const void *request, size_t request_len,
	file *const *files, size_t nfiles, const ipcbus_kread *read, size_t *reply_len)
{
	return identity_method_ctx_common(uid, caps, AUX_ROLE_NONE, path, name, request,
		request_len, files, nfiles, read, reply_len, false);
}

static int identity_method_lookup_caps(uid_t uid, uint64_t caps, const char *path,
	const char *name, const void *request, size_t request_len,
	file *const *files, size_t nfiles, const ipcbus_kread *read, size_t *reply_len)
{
	return identity_method_ctx_common(uid, caps, AUX_ROLE_NONE, path, name, request,
		request_len, files, nfiles, read, reply_len, true);
}

#ifdef CONFIG_MODULES
static void module_capability_tests(void)
{
	ipcbus_writer writer;
	const void *request;
	size_t length, response_length;
	int r;

	ipcbus_writer_init(&writer, NULL, 0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_map_end(&writer);
	r = ipcbus_writer_finish(&writer, &request, &length);
	if (check(!r, "encode module capability request")) {
		check(identity_method_ctx_caps(0, 1ULL<<NS_CAP_IPC_OWNER,
			"/kernel/modules", "Load", request, length, NULL, 0, NULL,
			&response_length) == EPERM,
			"root without CAP_SYS_MODULE cannot load a module");
		check(identity_method_ctx_caps(0, 1ULL<<NS_CAP_IPC_OWNER,
			"/kernel/modules", "Remove", request, length, NULL, 0, NULL,
			&response_length) == EPERM,
			"root without CAP_SYS_MODULE cannot remove a module");
		check(identity_method_ctx_caps(1234, 1ULL<<NS_CAP_SYS_MODULE,
			"/kernel/modules", "Load", request, length, NULL, 0, NULL,
			&response_length) == EINVAL,
			"non-root CAP_SYS_MODULE reaches module request validation");
	}
	ipcbus_writer_fini(&writer);
}
#endif

static void backend_capability_tests(void)
{
	static const struct {
		const char *path, *method, *message;
	} cases[] = {
		{"/kernel/cgroup", "Create", "cgroup Create requires CAP_SYS_ADMIN"},
		{"/kernel/cgroup", "Join", "cgroup Join requires CAP_SYS_ADMIN"},
		{"/kernel/efi", "Run", "EFI Run requires CAP_SYS_ADMIN"},
		{"/kernel/uevent", "Trigger", "device Trigger requires CAP_SYS_ADMIN"},
		{"/kernel/adb", "TcpStart", "ADB TCP requires CAP_SYS_ADMIN"},
		{"/kernel/network", "LinkCreate", "network link creation requires CAP_NET_ADMIN"},
		{"/kernel/system", "Sysrq", "system Sysrq requires CAP_SYS_ADMIN"},
		{"/kernel/firmware/smbios", "Load", "SMBIOS Load requires CAP_SYS_ADMIN"},
		{"/kernel/firmware/fdt", "Snapshot", "raw FDT requires CAP_SYS_ADMIN"},
		{"/kernel/firmware/acpi", "ReadTable", "raw ACPI requires CAP_SYS_ADMIN"},
	};
	ipcbus_writer writer;
	const void *request;
	size_t length, response_length;
	int r;

	ipcbus_writer_init(&writer, NULL, 0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer, "port"); ipcbus_write_int(&writer, 0);
	ipcbus_write_key(&writer, "processes"); ipcbus_write_bool(&writer, true);
	ipcbus_write_map_end(&writer);
	r = ipcbus_writer_finish(&writer, &request, &length);
	if (check(!r, "encode backend capability requests")) {
		for (size_t index = 0; index < ARRAY_SIZE(cases); index++)
			check(identity_method_ctx_caps(0, 1ULL<<NS_CAP_IPC_OWNER,
				cases[index].path, cases[index].method, request, length,
				NULL, 0, NULL, &response_length) == EACCES, cases[index].message);
		check(identity_method_lookup_caps(0, NS_CAP_FULL,
			"/kernel/network", "Sockets", request, length, NULL, 0, NULL,
			&response_length) == EACCES, "socket queries are reserved to netd");
		perm_cred service = {.uid = 0, .caps = NS_CAP_FULL, .role = AUX_ROLE_SERVICE,
			.unit = "thermal-status"};
		ipcbus_method *sockets = NULL;
		security_subject_capture(task_current(), &service.security);
		check(ipcbus_call_lookup("/kernel/network", "Sockets", &service, &sockets) == EACCES,
			"another service cannot query sockets");
		strlcpy(service.unit, "netd", sizeof(service.unit));
		if (check(!ipcbus_call_lookup("/kernel/network", "Sockets", &service, &sockets),
			"netd can query sockets"))
			ipcbus_method_put(sockets);
		check(identity_method_ctx_caps(1234, 1ULL<<NS_CAP_NET_ADMIN,
			"/kernel/network", "LinkCreate", request, length, NULL, 0, NULL,
			&response_length) == EINVAL,
			"non-root CAP_NET_ADMIN reaches network link validation");
		check(identity_method_ctx_caps(1234, 1ULL<<NS_CAP_SYS_ADMIN,
			"/kernel/system", "Sysrq", request, length, NULL, 0, NULL,
			&response_length) == EINVAL,
			"non-root CAP_SYS_ADMIN reaches Sysrq validation");
		check(identity_method_ctx_caps(1234, 1ULL<<NS_CAP_SYS_ADMIN,
			"/kernel/firmware/fdt", "Snapshot", request, length, NULL, 0, NULL,
			&response_length) == EINVAL,
			"non-root CAP_SYS_ADMIN reaches raw FDT validation");
		check(identity_method_ctx_caps(1234, 1ULL<<NS_CAP_SYS_ADMIN,
			"/kernel/firmware/acpi", "ReadTable", request, length, NULL, 0, NULL,
			&response_length) == EINVAL,
			"non-root CAP_SYS_ADMIN reaches raw ACPI validation");
		check(identity_method_ctx_caps(1234, 0,
			"/kernel/numa", "ListPage", request, length, NULL, 0, NULL,
			&response_length) == 0,
			"NUMA public inventory is callable without capabilities");
	}
	ipcbus_writer_fini(&writer);

	ipcbus_writer_init(&writer, NULL, 0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer, "prefix"); ipcbus_write_string(&writer, "/test/rootcaps-policy");
	ipcbus_write_key(&writer, "uid"); ipcbus_write_int(&writer, 1234);
	ipcbus_write_map_end(&writer);
	r = ipcbus_writer_finish(&writer, &request, &length);
	if (check(!r, "encode policy capability request")) {
		check(identity_method_ctx_caps(0, 1ULL<<NS_CAP_IPC_OWNER,
			"/kernel/ipcbus", "Policy", request, length, NULL, 0, NULL,
			&response_length) == EPERM,
			"CAP_IPC_OWNER cannot modify global policy");
		(void)ipcbus_policy_remove("/test/rootcaps-policy");
	}
	ipcbus_writer_fini(&writer);
}

static int identity_method_ctx_as(uid_t uid, unsigned role, const char *path, const char *name,
				  const void *request, size_t request_len,
				  file *const *files, size_t nfiles,
				  const ipcbus_kread *read, size_t *reply_len)
{
	return identity_method_ctx_common(uid, uid ? 0 : NS_CAP_FULL, role, path, name,
					request, request_len, files, nfiles,
					read, reply_len, true);
}

static int identity_method_files_as(uid_t uid,const char*path,const char*name,const void*request,
	size_t request_len,file*const*files,size_t nfiles,size_t*reply_len){
	return identity_method_ctx_as(uid,AUX_ROLE_NONE,path,name,request,request_len,files,nfiles,NULL,reply_len);
}

static int identity_method_as(uid_t uid,const char*path,const char*name,const void*request,
	size_t request_len,size_t*reply_len){
	return identity_method_files_as(uid,path,name,request,request_len,NULL,0,reply_len);
}

static int identity_method(const char*path,const char*name,const void*request,size_t request_len,
	size_t*reply_len){
	return identity_method_as(0,path,name,request,request_len,reply_len);
}

static int admin_method(const char*path,const char*name,const void*request,size_t request_len,size_t*reply_len){
	return identity_method_ctx_as(0,AUX_ROLE_ADMIN,path,name,request,request_len,NULL,0,NULL,reply_len);
}

static bool view_has_string(ipcbus_view array,const char*want){
	for(size_t i=0;i<ipcbus_view_count(array);i++){
		const char*value=ipcbus_view_string(ipcbus_view_at(array,i),NULL);
		if(value&&!strcmp(value,want))return true;
	}
	return false;
}

static bool view_is_string(ipcbus_view view,const char*want){
	const char*value=ipcbus_view_string(view,NULL);
	return value&&!strcmp(value,want);
}

static bool identity_capabilities(const char*path,bool device_side){
	static char value[4096];
	size_t len;
	if(ipcbus_kproperty_get(path,"Capabilities",value,sizeof(value),&len,NULL))return false;
	ipcbus_view map=ipcbus_view_root(value,len,NULL);
	ipcbus_view properties=ipcbus_view_get(map,"properties");
	ipcbus_view writable=ipcbus_view_get(map,"writable");
	ipcbus_view methods=ipcbus_view_get(map,"methods");
	ipcbus_view channels=ipcbus_view_get(map,"channels");
	int64_t version,max_transfer;
	if(!ipcbus_view_int(ipcbus_view_get(map,"schema_version"),&version)||version!=1||
	   !ipcbus_view_int(ipcbus_view_get(map,"max_transfer_bytes"),&max_transfer)||max_transfer||
	   ipcbus_view_type(properties)!=IPCBUS_TYPE_ARRAY||ipcbus_view_count(writable)||
	   ipcbus_view_type(methods)!=IPCBUS_TYPE_ARRAY||!view_has_string(channels,"Changed"))return false;
	if(device_side)
		return view_has_string(properties,"Instance")&&view_has_string(properties,"Generation")&&
			view_has_string(properties,"Links")&&view_has_string(properties,"Devnodes")&&
			view_has_string(methods,"Operate")&&view_has_string(methods,"Bind")&&
			view_has_string(methods,"Unbind")&&view_has_string(methods,"Reprobe");
	return view_has_string(properties,"DevicePaths")&&view_has_string(properties,"Instance")&&
		view_has_string(properties,"Generation")&&!ipcbus_view_count(methods);
}

static int device_operate(const char*path,int64_t instance,const char*action,bool extra){
	ipcbus_writer w;
	const void*data;
	size_t len,reply_len;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	if(instance){
		ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,instance);
	}
	if(action){
		ipcbus_write_key(&w,"action");ipcbus_write_string(&w,action);
	}
	if(extra){
		ipcbus_write_key(&w,"unknown");ipcbus_write_int(&w,1);
	}
	ipcbus_write_map_end(&w);
	int r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=identity_method(path,"Operate",data,len,&reply_len);
	ipcbus_writer_fini(&w);
	return r;
}

typedef struct identity_cursor{
	int64_t generation;
	char id[64];
	bool set;
}identity_cursor;

typedef struct identity_page{
	int64_t generation;
	identity_cursor next;
	size_t count;
}identity_page;

static int driver_page(size_t limit,const identity_cursor*cursor,char*previous,identity_page*page){
	ipcbus_writer w;
	const void*data;
	size_t len,reply_len;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"limit");ipcbus_write_int(&w,limit);
	if(cursor&&cursor->set){
		ipcbus_write_key(&w,"cursor");ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"generation");ipcbus_write_int(&w,cursor->generation);
		ipcbus_write_key(&w,"id");ipcbus_write_string(&w,cursor->id);
		ipcbus_write_map_end(&w);
	}
	ipcbus_write_map_end(&w);
	int r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=identity_method("/kernel/driver","ListPage",data,len,&reply_len);
	ipcbus_writer_fini(&w);
	if(r)return r;
	ipcbus_view root=ipcbus_view_root(reply,reply_len,NULL);
	ipcbus_view entries=ipcbus_view_get(root,"entries");
	if(ipcbus_view_type(entries)!=IPCBUS_TYPE_ARRAY||ipcbus_view_count(entries)>limit){
		log_error("driver page entries type=%d count=%zu limit=%zu",
			ipcbus_view_type(entries),ipcbus_view_count(entries),limit);
		return EBADMSG;
	}
	memset(page,0,sizeof(*page));
	if(!ipcbus_view_int(ipcbus_view_get(root,"generation"),&page->generation)||page->generation<0){
		log_error("driver page generation missing");
		return EBADMSG;
	}
	for(size_t i=0;i<ipcbus_view_count(entries);i++){
		ipcbus_view row=ipcbus_view_at(entries,i);
		const char*path=ipcbus_view_string(ipcbus_view_get(row,"path"),NULL);
		const char*id=ipcbus_view_string(ipcbus_view_get(row,"id"),NULL);
		int64_t instance=-1;
		char expected[IPCBUS_PATH_MAX];
		if(!path||!id||ipcbus_view_type(ipcbus_view_get(row,"device"))!=IPCBUS_TYPE_NULL||
		   !ipcbus_view_int(ipcbus_view_get(row,"instance"),&instance)||instance<1||
		   kobject_bus_path(expected,sizeof(expected),"/kernel/driver",id)||strcmp(path,expected)||
		   (previous[0]&&strcmp(previous,path)>=0))return EBADMSG;
		strlcpy(previous,path,IPCBUS_PATH_MAX);
		page->count++;
	}
	ipcbus_view next=ipcbus_view_get(root,"next");
	if(ipcbus_view_is_null(next))return 0;
	if(ipcbus_view_type(next)!=IPCBUS_TYPE_MAP||
	   !ipcbus_view_int(ipcbus_view_get(next,"generation"),&page->next.generation)||
	   page->next.generation<0)return EBADMSG;
	const char*id=ipcbus_view_string(ipcbus_view_get(next,"id"),NULL);
	if(!id||!*id||strlcpy(page->next.id,id,sizeof(page->next.id))>=sizeof(page->next.id))return EBADMSG;
	page->next.set=true;
	return 0;
}

static int driver_page_walk(identity_cursor*stale,size_t*entries,size_t*pages){
	identity_cursor cursor={0};
	char previous[IPCBUS_PATH_MAX]={0};
	int64_t generation=0;
	*entries=*pages=0;
	do{
		identity_page page;
		int r=driver_page(7,&cursor,previous,&page);
		if(r)return r;
		if(!*pages)generation=page.generation;
		else if(generation!=page.generation)return EAGAIN;
		(*pages)++;
		*entries+=page.count;
		if(stale&&!stale->set&&page.next.set)*stale=page.next;
		cursor=page.next;
	}while(cursor.set&&*pages<128);
	return cursor.set?EOVERFLOW:0;
}

static int device_page(size_t limit,const identity_cursor*cursor,char*previous,identity_page*page){
	ipcbus_writer w;
	const void*data;
	size_t len,reply_len;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"filter");ipcbus_write_string(&w,"all");
	ipcbus_write_key(&w,"limit");ipcbus_write_int(&w,limit);
	if(cursor&&cursor->set){
		ipcbus_write_key(&w,"cursor");ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"filter");ipcbus_write_string(&w,"all");
		ipcbus_write_key(&w,"generation");ipcbus_write_int(&w,cursor->generation);
		ipcbus_write_key(&w,"id");ipcbus_write_string(&w,cursor->id);
		ipcbus_write_map_end(&w);
	}
	ipcbus_write_map_end(&w);
	int r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=identity_method("/kernel/device","ListPage",data,len,&reply_len);
	ipcbus_writer_fini(&w);
	if(r)return r;
	ipcbus_view root=ipcbus_view_root(reply,reply_len,NULL);
	ipcbus_view entries=ipcbus_view_get(root,"entries");
	if(ipcbus_view_type(entries)!=IPCBUS_TYPE_ARRAY||ipcbus_view_count(entries)>limit){
		log_error("device page entries type=%d count=%zu limit=%zu",
			ipcbus_view_type(entries),ipcbus_view_count(entries),limit);
		return EBADMSG;
	}
	memset(page,0,sizeof(*page));
	if(!ipcbus_view_int(ipcbus_view_get(root,"generation"),&page->generation)||page->generation<0){
		log_error("device page generation missing");
		return EBADMSG;
	}
	for(size_t i=0;i<ipcbus_view_count(entries);i++){
		ipcbus_view row=ipcbus_view_at(entries,i);
		const char*path=ipcbus_view_string(ipcbus_view_get(row,"Path"),NULL);
		const char*id=ipcbus_view_string(ipcbus_view_get(row,"Id"),NULL);
		int64_t instance=-1;
		char expected[IPCBUS_PATH_MAX];
		if(!path||!id||!ipcbus_view_int(ipcbus_view_get(row,"instance"),&instance)||instance<1||
		   kobject_bus_path(expected,sizeof(expected),"/kernel/device",id)||strcmp(path,expected)||
		   (previous[0]&&strcmp(previous,path)>=0)){
			log_error("device row %zu path=%s id=%s instance=%lld previous=%s",
				i,path?:"(null)",id?:"(null)",(long long)instance,previous);
			return EBADMSG;
		}
		strlcpy(previous,path,IPCBUS_PATH_MAX);
		page->count++;
	}
	ipcbus_view next=ipcbus_view_get(root,"next");
	if(ipcbus_view_is_null(next))return 0;
	if(ipcbus_view_type(next)!=IPCBUS_TYPE_MAP||
	   !ipcbus_view_int(ipcbus_view_get(next,"generation"),&page->next.generation)||
	   page->next.generation<0)return EBADMSG;
	const char*id=ipcbus_view_string(ipcbus_view_get(next,"id"),NULL);
	if(!id||!*id||strlcpy(page->next.id,id,sizeof(page->next.id))>=sizeof(page->next.id))return EBADMSG;
	page->next.set=true;
	return 0;
}

static int device_page_walk(identity_cursor*stale,size_t*entries,size_t*pages){
	identity_cursor cursor={0};
	char previous[IPCBUS_PATH_MAX]={0};
	int64_t generation=0;
	*entries=*pages=0;
	do{
		identity_page page;
		int r=device_page(7,&cursor,previous,&page);
		if(r)return r;
		if(!*pages)generation=page.generation;
		else if(generation!=page.generation)return EAGAIN;
		(*pages)++;
		*entries+=page.count;
		if(stale&&!stale->set&&page.next.set)*stale=page.next;
		cursor=page.next;
	}while(cursor.set&&*pages<128);
	return cursor.set?EOVERFLOW:0;
}

static int property_int(const char*path,const char*name,int64_t*value){
	char buf[256];
	size_t len;
	if(ipcbus_kproperty_get(path,name,buf,sizeof(buf),&len,NULL))return errno?:EIO;
	return ipcbus_view_int(ipcbus_view_root(buf,len,NULL),value)?0:EBADMSG;
}

static uint64_t system_value[16384];
static char boot_cmdline_saved[8192];
static char boot_cmdline_raw[8192];
static char boot_cmdline_public[8192];
static char boot_id_first[64],boot_id_second[64];

static int object_property(const char*path,const char*name,ipcbus_view*out){
	size_t len;
	if(ipcbus_kproperty_get(path,name,system_value,sizeof(system_value),&len,NULL))
		return errno?:EIO;
	*out=ipcbus_view_root(system_value,len,NULL);
	return 0;
}

static int system_property(const char*name,ipcbus_view*out){
	return object_property("/kernel/system",name,out);
}

typedef struct system_memory_formatter_fixture{
	system_memory sample;
	unsigned calls;
	bool corrupt_second;
}system_memory_formatter_fixture;

static void system_memory_formatter_hook(system_memory*out,void*data){
	system_memory_formatter_fixture*fixture=data;
	*out=fixture->sample;
	fixture->calls++;
	if(fixture->corrupt_second&&fixture->calls==2){
		out->free_bytes=out->total_bytes;
		out->available_bytes=out->free_bytes;
	}
}

static bool system_memory_text_value(
	const char*text,const char*key,uint64_t*out
){
	const char*value=strstr(text,key);
	if(!value)return false;
	value+=strlen(key);
	while(*value==' '||*value=='\t')value++;
	*out=strtoull(value,NULL,10)*1024;
	return true;
}

static bool system_memory_property_value(
	ipcbus_view view,const char*key,uint64_t*out
){
	int64_t value;
	if(!ipcbus_view_int(ipcbus_view_get(view,key),&value)||value<0)return false;
	*out=(uint64_t)value;
	return true;
}

static void system_memory_formatter_tests(void){
	system_memory_formatter_fixture fixture={
		.sample={
			.sample_ns=123456789,
			.total_bytes=128*PAGE_SIZE,
			.free_bytes=48*PAGE_SIZE,
			.have_available=true,
			.available_bytes=48*PAGE_SIZE,
		},
	};
	text_buffer text={0};
	ipcbus_view view={0};
	uint64_t proc_total,proc_free,proc_available;
	uint64_t bus_total,bus_free,bus_available;
	system_memory_set_test_hook(system_memory_formatter_hook,&fixture);
	check(!build_meminfo(&text)&&text.data&&
		system_memory_text_value(text.data,"MemTotal:",&proc_total)&&
		system_memory_text_value(text.data,"MemFree:",&proc_free)&&
		system_memory_text_value(text.data,"MemAvailable:",&proc_available),
		"proc meminfo exposes the fixed memory snapshot");
	check(!system_property("Memory",&view)&&
		system_memory_property_value(view,"total_bytes",&bus_total)&&
		system_memory_property_value(view,"free_bytes",&bus_free)&&
		system_memory_property_value(view,"available_bytes",&bus_available)&&
		proc_total==bus_total&&proc_free==bus_free&&
		proc_available==bus_available&&
		bus_total==fixture.sample.total_bytes&&
		bus_free==fixture.sample.free_bytes&&
		bus_available==fixture.sample.available_bytes,
		"procfs and IPCBUS format the same memory snapshot counters");
	free(text.data);
	text=(text_buffer){0};
	fixture.calls=0;
	fixture.corrupt_second=true;
	system_memory_set_test_hook(system_memory_formatter_hook,&fixture);
	check(!build_meminfo(&text)&&text.data&&
		!system_property("Memory",&view)&&
		system_memory_text_value(text.data,"MemFree:",&proc_free)&&
		system_memory_property_value(view,"free_bytes",&bus_free)&&
		proc_free!=bus_free,
		"memory counter mismatch is rejected by the formatter comparison");
	free(text.data);
	system_memory_set_test_hook(NULL,NULL);
}

static int property_string(const char*path,const char*name,char*out,size_t cap){
	ipcbus_view view;
	if(object_property(path,name,&view))return errno?:EIO;
	const char*value=ipcbus_view_string(view,NULL);
	if(!value)return EBADMSG;
	if(strlcpy(out,value,cap)>=cap)return ENOSPC;
	return 0;
}

static int system_snapshot_call(
	const char*name,int64_t generation,int64_t limit,
	const char*cursor,size_t*reply_len
){
	ipcbus_writer w;
	const void*data;
	size_t len;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"property");ipcbus_write_string(&w,name);
	if(limit){
		ipcbus_write_key(&w,"limit");ipcbus_write_int(&w,limit);
	}
	if(generation>=0){
		ipcbus_write_key(&w,"generation");ipcbus_write_int(&w,generation);
	}
	if(cursor){
		ipcbus_write_key(&w,"cursor");ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"generation");ipcbus_write_int(&w,generation);
		ipcbus_write_key(&w,"id");ipcbus_write_string(&w,cursor);
		ipcbus_write_map_end(&w);
	}
	ipcbus_write_map_end(&w);
	int r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=identity_method("/kernel/system","Snapshot",data,len,reply_len);
	ipcbus_writer_fini(&w);
	return r;
}

static int system_sysrq_call(const char*key){
	ipcbus_writer w;
	const void*data;
	size_t len,reply_len=0;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"key");ipcbus_write_string(&w,key);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=identity_method("/kernel/system","Sysrq",data,len,&reply_len);
	ipcbus_writer_fini(&w);
	return r;
}

static int system_reboot_timeout_call_as(uid_t uid,int64_t seconds){
	ipcbus_writer w;
	const void*data;
	size_t len,reply_len=0;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"seconds");ipcbus_write_int(&w,seconds);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=identity_method_as(uid,"/kernel/system","SetRebootTimeout",data,len,&reply_len);
	ipcbus_writer_fini(&w);
	return r;
}

static int system_reboot_timeout_call(int64_t seconds){
	return system_reboot_timeout_call_as(0,seconds);
}

/* A test-only deadline a day ahead, moved and cancelled as root, refused to others. */
static void system_reboot_timeout_armed_tests(void){
	unsigned now=(unsigned)(timer_read_milliseconds()/1000U);
	int64_t remaining=-1;
	size_t rlen=0;
	if(!check(!kern_reboot_timeout_test_arm(now+86400U),"arm a test-only boot deadline"))return;
	check(system_reboot_timeout_call_as(1000,now+7200)==EACCES&&
		identity_method_as(1000,"/kernel/system","CancelRebootTimeout",NULL,0,&rlen)==EACCES,
		"a non-root caller cannot move or cancel the boot deadline");
	check(!system_reboot_timeout_call(now+7200)&&
		!property_int("/kernel/system","RebootTimeout",&remaining)&&
		remaining>0&&remaining<=7200LL*1000,
		"system SetRebootTimeout moves the deadline that RebootTimeout reports");
	check(!identity_method("/kernel/system","CancelRebootTimeout",NULL,0,&rlen)&&
		!property_int("/kernel/system","RebootTimeout",&remaining)&&remaining==0,
		"system CancelRebootTimeout removes the boot deadline");
	if(kern_reboot_timeout_remaining_ms())(void)kern_reboot_timeout_cancel();
}

typedef struct sysrq_mock{char keys[4];size_t count;}sysrq_mock;

static int sysrq_mock_call(char key,void*priv){
	sysrq_mock*mock=priv;
	if(mock->count<ARRAYLEN(mock->keys))mock->keys[mock->count++]=key;
	return 0;
}

static void system_sysrq_tests(void){
	sysrq_mock mock={0};
	size_t done=0,rlen=0;
	ipcbus_method*method=NULL;
	perm_cred denied={.uid=1000,.gid=1000};
	security_subject_capture(task_current(),&denied.security);
	kern_sysrq_test_override(sysrq_mock_call,&mock);
	check(kern_sysrq_validate('b')==0&&kern_sysrq_validate('c')==0&&
		kern_sysrq_validate('x')==EOPNOTSUPP,
		"sysrq validation names exactly reset and crash");
	check(!system_sysrq_call("b")&&mock.count==1&&mock.keys[0]=='b',
		"system Sysrq dispatches its one validated key");
	check(system_sysrq_call("x")==EOPNOTSUPP&&mock.count==1,
		"system Sysrq rejects an unknown action without dispatch");
	check(system_sysrq_call("bc")==EINVAL&&system_sysrq_call("")==EINVAL&&
		identity_method("/kernel/system","Sysrq",NULL,0,&rlen)==EINVAL&&mock.count==1,
		"system Sysrq rejects malformed requests before dispatch");
	check(ipcbus_call_lookup("/kernel/system","Sysrq",&denied,&method)==EACCES&&!method,
		"system Sysrq denies a non-root caller before dispatch");
	/* Test boots set no reboot_timeout=, so there is nothing to cancel. */
	int64_t remaining=-1;
	check(!property_int("/kernel/system","RebootTimeout",&remaining)&&remaining==0,
		"system RebootTimeout reports no boot deadline");
	check(identity_method("/kernel/system","CancelRebootTimeout",NULL,0,&rlen)==ENOENT,
		"system CancelRebootTimeout reports a missing boot deadline");
	check(ipcbus_call_lookup("/kernel/system","CancelRebootTimeout",&denied,&method)==EACCES&&!method,
		"system CancelRebootTimeout denies a non-root caller");
	check(system_reboot_timeout_call(3600)==ENOENT&&system_reboot_timeout_call(0)==EINVAL&&
		identity_method("/kernel/system","SetRebootTimeout",NULL,0,&rlen)==EINVAL,
		"system SetRebootTimeout needs a deadline and a positive seconds value");
	check(ipcbus_call_lookup("/kernel/system","SetRebootTimeout",&denied,&method)==EACCES&&!method,
		"system SetRebootTimeout denies a non-root caller");
	check(identity_method_ctx_caps(1000, 0, "/kernel/system", "Sysrq", NULL, 0,
		NULL, 0, NULL, &rlen) == EACCES,
		"system Sysrq denies a caller without CAP_SYS_ADMIN");
	check(!kern_sysrq_proc_write("x",1,&done)&&done==1&&mock.count==1,
		"proc sysrq preserves Linux unknown-key success without dispatch");
	check(!kern_sysrq_proc_write("_bc",3,&done)&&done==3&&mock.count==3&&
		mock.keys[1]=='b'&&mock.keys[2]=='c',
		"proc sysrq uses the shared dispatcher for bulk keys");
	kern_sysrq_test_override(NULL,NULL);
}

static device*object_device_firmware(device*parent,bool downstream){
	static uint64_t storage[4096];
	static fdt tree;
	static of_node nodes[2];
	if(!tree){
		if(fdt_create_empty_tree(storage,sizeof(storage)))return NULL;
		tree=storage;
		int off=fdt_add_subnode(tree,0,"ipcbus-mainline");
		if(off<0||fdt_setprop_string(tree,off,"compatible","test,ipcbus-identity"))return NULL;
		off=fdt_add_subnode(tree,0,"ipcbus-downstream");
		if(off<0||fdt_setprop_string(tree,off,"compatible","qcom,ipcbus-identity"))return NULL;
		off=of_subnode_offset(tree,0,"ipcbus-mainline");
		if(off<0)return NULL;
		nodes[0]=(of_node){.fdt=&tree,.node=off};
		off=of_subnode_offset(tree,0,"ipcbus-downstream");
		if(off<0)return NULL;
		nodes[1]=(of_node){.fdt=&tree,.node=off};
	}
	device*dev=device_create_by_driver(&object_driver);
	if(!dev)return NULL;
	if(device_fill_of_node(dev,&nodes[downstream])||device_register(parent,dev)){
		free(dev);
		return NULL;
	}
	return dev;
}

typedef struct identity_read_race{
	const char*path;
	completion done;
	char value[64];
	size_t len;
	int result;
}identity_read_race;

static int identity_read_worker(void*data){
	identity_read_race*race=data;
	race->result=ipcbus_kproperty_get(race->path,"Name",race->value,sizeof(race->value),
		&race->len,NULL);
	complete(&race->done);
	return 0;
}

typedef struct identity_remove_race{
	device*dev;
	completion started,done;
	int result;
}identity_remove_race;

static int identity_remove_worker(void*data){
	identity_remove_race*race=data;
	complete(&race->started);
	race->result=device_unregister(race->dev);
	complete(&race->done);
	return 0;
}

static void device_identity_tests(void){
	static char path[256],child_path[256],collision_path[256],firmware_path[256];
	static char downstream_path[256],driver[256];
	static char value[4096],old_links[4096];
	size_t len,old_links_len=0,page_entries=0,page_pages=0;
	int64_t parent_instance=0,child_instance=0,old_instance=0,generation=0,old_generation=0;
	int64_t driver_instance=0;
	int64_t device_root_before=0,device_root_after=0,driver_root_before=0,driver_root_after=0;
	unsigned probes_before=0,removes_before=0;
	int error=0;
	uint64_t version=0;
	device*parent=NULL,*child=NULL,*collision=NULL,*firmware=NULL,*downstream=NULL,*duplicate=NULL;
	identity_cursor stale={0},device_stale={0};
	check(!kobject_bus_path(path,sizeof(path),"/kernel/device","unit:a_b")&&
		!strcmp(path,"/kernel/device/unit_3aa_5fb")&&
		kobject_bus_path(path,8,"/kernel/device","unit:a_b")==ENAMETOOLONG&&
		kobject_bus_path(path,sizeof(path),"/kernel/device","")==EINVAL,
		"canonical path encoding is unambiguous and bounded");
	check(!property_int("/kernel/device","Generation",&device_root_before)&&
		!property_int("/kernel/driver","Generation",&driver_root_before),
		"device and driver roots publish generations");
	parent=object_device("dev:parent",drv_system);
	child=parent?object_device("dev_child",parent):NULL;
	collision=parent?object_device("dev:child",drv_system):NULL;
	firmware=parent?object_device_firmware(parent,false):NULL;
	downstream=parent?object_device_firmware(parent,true):NULL;
	duplicate=parent?object_device_error(child?child->id:"missing",parent,&error):NULL;
	if(!check(parent&&child&&collision&&firmware&&downstream&&!duplicate&&error==EEXIST,
		"register canonical identity fixtures and reject a duplicate ID"))goto out;
	log_debug("identity fixtures: parent=%s child=%s firmware=%s downstream=%s",
		parent->id,child->id,firmware->id,downstream->id);
	probes_before=object_probes;
	check(!driver_call_probe(parent)&&!driver_call_probe(child)&&
		!driver_call_probe(collision)&&!driver_call_probe(firmware)&&
		!driver_call_probe(downstream)&&object_probes==probes_before+5,
		"start identity fixtures");
	device_bus_flush();
	(void)kobject_bus_path(path,sizeof(path),"/kernel/device",parent->id);
	check(!ipcbus_kproperty_get(path,"Instance",value,sizeof(value),&len,&version)&&
		ipcbus_view_int(ipcbus_view_root(value,len,NULL),&parent_instance)&&parent_instance>=1,
		"device instance is a positive boot-local identity");
	check(parent->bus_instance==(uint64_t)parent_instance,
		"device bus instance mirrors the published identity");
	(void)kobject_bus_path(child_path,sizeof(child_path),"/kernel/device",child->id);
	check(!ipcbus_kproperty_get(child_path,"Instance",value,sizeof(value),&len,&version)&&
		ipcbus_view_int(ipcbus_view_root(value,len,NULL),&child_instance)&&
		child_instance>parent_instance,"device instances are distinct and monotonic");
	check(identity_capabilities(child_path,true)&&identity_capabilities(path,true),
		"software and firmware devices share the complete identity schema");
	check(!ipcbus_kproperty_get(path,"Links",value,sizeof(value),&len,&version),
		"read the parent's canonical device links");
	if(len){
		ipcbus_view links=ipcbus_view_root(value,len,NULL);
		check(view_has_string(ipcbus_view_get(links,"children"),child_path),
			"children links use canonical device paths");
	}
	check(!ipcbus_kproperty_get(child_path,"Links",value,sizeof(value),&len,&version)&&len,
		"read the child's canonical device links");
	if(len){
		ipcbus_view links=ipcbus_view_root(value,len,NULL);
		const char*parent_path=ipcbus_view_string(ipcbus_view_get(links,"parent"),NULL);
		const char*child_driver=ipcbus_view_string(ipcbus_view_get(links,"driver"),NULL);
		check(parent_path&&!strcmp(parent_path,path),
			"parent link uses the canonical device path");
		check(child_driver&&!strcmp(child_driver,"/kernel/driver/ipcbus-object"),
			"driver link uses the canonical driver path");
	}
	(void)kobject_bus_path(collision_path,sizeof(collision_path),"/kernel/device",collision->id);
	(void)kobject_bus_path(firmware_path,sizeof(firmware_path),"/kernel/device",firmware->id);
	check(strcmp(child_path,collision_path)&&!ipcbus_kproperty_get(child_path,"OfPath",value,sizeof(value),&len,&version)&&
		view_is_string(ipcbus_view_root(value,len,NULL),""),
		"software devices keep an empty firmware path beside the canonical identity");
	check(!ipcbus_kproperty_get(firmware_path,"OfPath",value,sizeof(value),&len,&version)&&
		view_is_string(ipcbus_view_root(value,len,NULL),"/ipcbus-mainline"),
		"mainline firmware path reaches the device schema");
	if(!view_is_string(ipcbus_view_root(value,len,NULL),"/ipcbus-mainline"))
		log_error("mainline firmware path: %s",ipcbus_view_string(ipcbus_view_root(value,len,NULL),NULL)?:"(null)");
	check(!ipcbus_kproperty_get(firmware_path,"Compatible",value,sizeof(value),&len,&version)&&
		ipcbus_view_count(ipcbus_view_root(value,len,NULL))==1,
		"mainline firmware compatible data reaches the device schema");
	(void)kobject_bus_path(downstream_path,sizeof(downstream_path),"/kernel/device",downstream->id);
	check(!ipcbus_kproperty_get(downstream_path,"OfPath",value,sizeof(value),&len,&version)&&
		view_is_string(ipcbus_view_root(value,len,NULL),"/ipcbus-downstream"),
		"downstream firmware path reaches the device schema");
	check(!ipcbus_kproperty_get(downstream_path,"Compatible",value,sizeof(value),&len,&version)&&
		ipcbus_view_count(ipcbus_view_root(value,len,NULL))==1,
		"downstream firmware compatible data reaches the device schema");
	check(identity_capabilities(downstream_path,true),
		"downstream firmware identity reaches the same device schema");
	check(!ipcbus_kproperty_get(child_path,"Devnodes",value,sizeof(value),&len,&version)&&
		!ipcbus_view_count(ipcbus_view_root(value,len,NULL)),
		"a device without registered nodes publishes an empty devnode inventory");
	check(!property_int(child_path,"Generation",&generation)&&generation>=1,
		"device generation is published");
	(void)kobject_bus_path(driver,sizeof(driver),"/kernel/driver",object_driver.id);
	check(!ipcbus_kproperty_get(driver,"DevicePaths",value,sizeof(value),&len,&version),
		"read driver device paths");
	if(len){
		char expected[5][IPCBUS_PATH_MAX];
		bool seen[5]={0};
		(void)kobject_bus_path(expected[0],sizeof(expected[0]),"/kernel/device",parent->id);
		(void)kobject_bus_path(expected[1],sizeof(expected[1]),"/kernel/device",child->id);
		(void)kobject_bus_path(expected[2],sizeof(expected[2]),"/kernel/device",collision->id);
		(void)kobject_bus_path(expected[3],sizeof(expected[3]),"/kernel/device",firmware->id);
		(void)kobject_bus_path(expected[4],sizeof(expected[4]),"/kernel/device",downstream->id);
		ipcbus_view paths=ipcbus_view_root(value,len,NULL);
		for(size_t i=0;i<ipcbus_view_count(paths);i++){
			const char*at=ipcbus_view_string(ipcbus_view_at(paths,i),NULL);
			for(size_t j=0;at&&j<ARRAY_SIZE(seen);j++)if(!strcmp(at,expected[j]))seen[j]=true;
		}
		check(seen[0]&&seen[1]&&seen[2]&&seen[3]&&seen[4],
			"driver publication exposes every associated device path");
	}
	check(!ipcbus_kproperty_get(driver,"Instance",value,sizeof(value),&len,&version)&&
		ipcbus_view_int(ipcbus_view_root(value,len,NULL),&driver_instance)&&driver_instance>=1,
		"driver instance is published");
	check(identity_capabilities(driver,false),"driver capabilities describe public discovery state");
	int device_page_result=device_page_walk(&device_stale,&page_entries,&page_pages);
	if(device_page_result)
		log_error("device ListPage walk failed: %d, entries %zu, pages %zu",
			device_page_result,page_entries,page_pages);
	check(!device_page_result&&device_stale.set&&page_entries>4&&page_pages>1,
		"device ListPage is bounded, path-ordered and includes instances");
	check(!driver_page_walk(&stale,&page_entries,&page_pages)&&stale.set&&page_entries>4&&
		page_pages>1,"driver ListPage is bounded, ordered and continues with a cursor");
	removes_before=object_removes;
	check(device_operate(child_path,child_instance+1000,"unbind",false)==ESTALE&&
		object_removes==removes_before,"Operate rejects a stale device instance");
	check(device_operate(child_path,child_instance,"unbind",true)==EINVAL&&
		object_removes==removes_before,"Operate rejects unknown request keys");
	check(device_operate(child_path,0,"unbind",false)==EINVAL&&device_operate(child_path,child_instance,"invalid",false)==EINVAL,
		"Operate validates required arguments and actions");
	int unbind_result=device_operate(child_path,child_instance,"unbind",false);
	device_bus_flush();
	check(!unbind_result&&object_removes==removes_before+1,
		"Operate unbind uses the existing remove path");
	check(!property_int(child_path,"Generation",&old_generation)&&old_generation>generation,
		"Operate unbind uses the existing remove path and advances generation");
	check(!ipcbus_kproperty_get(child_path,"Links",value,sizeof(value),&len,&version)&&
		ipcbus_view_is_null(ipcbus_view_get(ipcbus_view_root(value,len,NULL),"driver"))&&
		!property_int(child_path,"Instance",&old_instance)&&old_instance==child_instance,
		"unbind preserves identity and clears only the driver link");
	static char page_path[IPCBUS_PATH_MAX];
	page_path[0]=0;
	check(device_page(7,&device_stale,page_path,&(identity_page){0})==ESTALE,
		"a device cursor is rejected after device relations change");
	page_path[0]=0;
	check(driver_page(7,&stale,page_path,&(identity_page){0})==ESTALE,
		"a driver cursor is rejected after device relations change");
	probes_before=object_probes;
	int bind_result=device_operate(child_path,child_instance,"bind",false);
	device_bus_flush();
	const char*linked_driver=NULL;
	check(!bind_result&&object_probes==probes_before+1&&
		!ipcbus_kproperty_get(child_path,"Links",value,sizeof(value),&len,&version)&&
		(linked_driver=ipcbus_view_string(ipcbus_view_get(ipcbus_view_root(value,len,NULL),"driver"),NULL))&&
		!strcmp(linked_driver,"/kernel/driver/ipcbus-object"),
		"Operate bind restores the canonical driver link through the probe path");
	check(!property_int(child_path,"Instance",&old_instance)&&old_instance==child_instance&&
		!property_int(child_path,"Generation",&generation)&&generation>old_generation,
		"rebind keeps instance and path while advancing generation");
	completion reader_entered,reader_release,reader_expired;
	completion_init(&reader_entered,"identity-read-entered");
	completion_init(&reader_release,"identity-read-release");
	completion_init(&reader_expired,"identity-read-expired");
	identity_read_race read={.path=child_path};
	completion_init(&read.done,"identity-read-done");
	device_bus_test_hold_reader(child->id,&reader_entered,&reader_release,&reader_expired);
	task*reader=task_create_kernel_ex("identity-read",identity_read_worker,&read,TASK_PRIORITY_DEFAULT,false);
	bool reader_started=reader&&!task_start(reader);
	check(reader_started&&!selftest_wait_completion(&reader_entered),
		"hold a device reader across rebind");
	int race_unbind=reader_started?device_operate(child_path,child_instance,"unbind",false):-EIO;
	int race_bind=reader_started?device_operate(child_path,child_instance,"bind",false):-EIO;
	if(reader_started)complete_all(&reader_release);
	if(reader_started)task_join(reader,NULL);
	else if(reader)task_free(reader);
	device_bus_test_hold_reader(NULL,NULL,NULL,NULL);
	device_bus_flush();
	check(reader_started&&!race_unbind&&!race_bind&&!read.result&&read.len,
		"rebind drains a reader without changing its canonical identity");
	check(!ipcbus_kproperty_get(child_path,"Links",old_links,sizeof(old_links),&old_links_len,&version),
		"capture an immutable links snapshot");
	completion remove_entered,remove_release,remove_expired;
	completion_init(&remove_entered,"identity-remove-read-entered");
	completion_init(&remove_release,"identity-remove-read-release");
	completion_init(&remove_expired,"identity-remove-read-expired");
	identity_read_race remove_read={.path=child_path};
	completion_init(&remove_read.done,"identity-remove-read-done");
	identity_remove_race removal={.dev=child};
	completion_init(&removal.started,"identity-remove-started");
	completion_init(&removal.done,"identity-remove-done");
	device_bus_test_hold_reader(child->id,&remove_entered,&remove_release,&remove_expired);
	reader=task_create_kernel_ex("identity-remove-read",identity_read_worker,&remove_read,
		TASK_PRIORITY_DEFAULT,false);
	reader_started=reader&&!task_start(reader);
	check(reader_started&&!selftest_wait_completion(&remove_entered),
		"hold a device reader across removal");
	task*remover=task_create_kernel_ex("identity-remove",identity_remove_worker,&removal,
		TASK_PRIORITY_DEFAULT,false);
	bool remover_started=remover&&!task_start(remover);
	if(remover_started)wait_for_completion(&removal.started);
	if(reader_started)complete_all(&remove_release);
	if(reader_started)task_join(reader,NULL);
	else if(reader)task_free(reader);
	if(remover_started)task_join(remover,NULL);
	else if(remover)task_free(remover);
	device_bus_test_hold_reader(NULL,NULL,NULL,NULL);
	if(remover_started&&!removal.result)free(child);
	else object_device_free(child);
	child=NULL;
	device_bus_flush();
	check(reader_started&&remover_started&&!removal.result&&
		(!remove_read.result||remove_read.result==ENODEV),
		"removal drains a reader before releasing the device identity");
	(void)kobject_bus_path(path,sizeof(path),"/kernel/device",parent->id);
	check(!ipcbus_kproperty_get(path,"Links",value,sizeof(value),&len,&version)&&
		!view_has_string(ipcbus_view_get(ipcbus_view_root(value,len,NULL),"children"),child_path),
		"removal updates the parent's canonical child links");
	check(!ipcbus_kproperty_get(driver,"DevicePaths",value,sizeof(value),&len,&version)&&
		!view_has_string(ipcbus_view_root(value,len,NULL),child_path),
		"removal updates driver path discovery");
	check(ipcbus_kproperty_get(child_path,"Instance",value,sizeof(value),&len,&version),
		"removal unregisters the device leaf");
	check(old_links_len&&ipcbus_view_type(ipcbus_view_root(old_links,old_links_len,NULL))==IPCBUS_TYPE_MAP,
		"a returned links snapshot survives device teardown");
	child=object_device("dev_child",parent);
	if(!check(child,"recreate a device with the reused ID")){
		check(false,"a reused ID receives a new boot-local instance");
		goto out;
	}
	device_bus_flush();
	int instance_read=ipcbus_kproperty_get(child_path,"Instance",value,sizeof(value),&len,&version);
	if(instance_read||!ipcbus_view_int(ipcbus_view_root(value,len,NULL),&generation))
		log_error("reused instance read failed: %d, len %zu",instance_read,len);
	check(!instance_read&&ipcbus_view_int(ipcbus_view_root(value,len,NULL),&generation)&&
		generation>old_instance,
		"a reused ID receives a new boot-local instance");
	device_bus_flush();
	check(!property_int("/kernel/device","Generation",&device_root_after)&&
		device_root_after>device_root_before&&!property_int("/kernel/driver","Generation",&driver_root_after)&&
		driver_root_after>driver_root_before,"root generations track registry changes");
	{
		static const char *const methods[] = {"Bind", "Unbind", "Reprobe"};
		static const char *const messages[] = {
			"device Bind requires CAP_SYS_ADMIN",
			"device Unbind requires CAP_SYS_ADMIN",
			"device Reprobe requires CAP_SYS_ADMIN",
		};
		size_t response_length;

		for (size_t index = 0; index < ARRAY_SIZE(methods); index++)
			check(identity_method_ctx_caps(0, 1ULL<<NS_CAP_IPC_OWNER,
				child_path, methods[index], NULL, 0, NULL, 0, NULL,
				&response_length) == EACCES, messages[index]);
	}
out:
	object_device_free(duplicate);
	object_device_free(downstream);
	object_device_free(firmware);
	object_device_free(collision);
	object_device_free(child);
	object_device_free(parent);
	device_bus_flush();
}

static void event_object_tests(void){
	int64_t before=0,after=0,oldest=0,dropped=0;
	check(!property_int("/kernel/uevent","Sequence",&before)&&
		!property_int("/kernel/uevent","OldestSequence",&oldest)&&
		!property_int("/kernel/uevent","Dropped",&dropped),
		"event sequence and journal properties are typed integers");
	check(!kernel_uevent("change","/kernel/device/event-object","test",
		"event-object","",7,NULL,0)&&
		!property_int("/kernel/uevent","Sequence",&after)&&after>before,
		"events advance the global sequence without a listener");
	ipcbus_writer w;
	const void*data;
	size_t len;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"after");ipcbus_write_int(&w,before);
	ipcbus_write_key(&w,"limit");ipcbus_write_int(&w,64);
	ipcbus_write_map_end(&w);
	int r=ipcbus_writer_finish(&w,&data,&len);
	size_t rlen=0;
	check(identity_method("/kernel/uevent","Replay",NULL,0,&rlen)==EACCES,
		"root without a system role cannot replay kernel events");
	if(!r)r=admin_method("/kernel/uevent","Replay",data,len,&rlen);
	ipcbus_writer_fini(&w);
	check(!r,"Replay accepts a bounded journal request");
	ipcbus_view page=ipcbus_view_root(reply,rlen,NULL);
	ipcbus_view events=ipcbus_view_get(page,"events");
	ipcbus_view event={0};
	for(size_t i=0;i<ipcbus_view_count(events);i++){
		ipcbus_view candidate=ipcbus_view_at(events,i);
		const char*id=ipcbus_view_string(ipcbus_view_get(candidate,"DEVICE"),NULL);
		if(id&&!strcmp(id,"event-object"))event=candidate;
	}
	int64_t instance=0,monotonic=0,event_seq=0;
	check(view_is_string(ipcbus_view_get(event,"ACTION"),"change")&&
		ipcbus_view_int(ipcbus_view_get(event,"INSTANCE"),&instance)&&instance==7&&
		ipcbus_view_int(ipcbus_view_get(event,"MONOTONIC_NS"),&monotonic)&&monotonic>0&&
		ipcbus_view_int(ipcbus_view_get(event,"SEQNUM"),&event_seq)&&event_seq>before,
		"journal records carry identity, instance, sequence, and monotonic time");
	ipcbus_view next=ipcbus_view_get(page,"next");
	int64_t next_seq=0;
	check(ipcbus_view_is_null(next)||ipcbus_view_int(next,&next_seq),"Replay returns a bounded next cursor");
	ipcbus_writer_reset(&w);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"after");ipcbus_write_int(&w,after);
	ipcbus_write_key(&w,"bogus");ipcbus_write_bool(&w,true);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=admin_method("/kernel/uevent","Replay",data,len,&rlen);
	ipcbus_writer_fini(&w);
	check(r==EINVAL,"Replay rejects unknown request keys");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"after");ipcbus_write_int(&w,after+1000);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=admin_method("/kernel/uevent","Replay",data,len,&rlen);
	ipcbus_writer_fini(&w);
	check(r==EINVAL,"Replay rejects a future cursor");
	for(unsigned i=0;i<600;i++)(void)kernel_uevent("change","/kernel/device/event-overflow",
		"test","event-overflow","",0,NULL,0);
	int64_t dropped_after;
	check(!property_int("/kernel/uevent","Dropped",&dropped_after)&&dropped_after>dropped,
		"journal overwrite accounts for dropped events");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"after");ipcbus_write_int(&w,1);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=admin_method("/kernel/uevent","Replay",data,len,&rlen);
	ipcbus_writer_fini(&w);
	check(r==EOVERFLOW,"Replay reports an expired cursor");
}

static void block_object_tests(void){
	static uint64_t value[8192];
	gendisk*disk=NULL;
	check(!ramdisk_create("ipcbus-block",makedev(242,200),16U*BLOCK_SECTOR_SIZE,&disk)&&disk,
		"register a synthetic block inventory fixture");
	if(!disk)return;
	block_objects_flush();
	size_t rlen=0;
	int r=identity_method("/kernel/block","BlockListPage",NULL,0,&rlen);
	check(!r,"enumerate the block inventory through BlockListPage");
	ipcbus_view page=ipcbus_view_root(reply,rlen,NULL);
	ipcbus_view entries=ipcbus_view_get(page,"entries");
	ipcbus_view row={0};
	for(size_t i=0;i<ipcbus_view_count(entries);i++){
		ipcbus_view candidate=ipcbus_view_at(entries,i);
		const char*name=ipcbus_view_string(ipcbus_view_get(candidate,"name"),NULL);
		if(name&&!strcmp(name,"ipcbus-block"))row=candidate;
	}
	int64_t instance=0,diskseq=0,size_bytes=0;
	bool media_supported=false;
	check(view_is_string(ipcbus_view_get(row,"path"),"/kernel/block/ipcbus-block")&&
		ipcbus_view_int(ipcbus_view_get(row,"instance"),&instance)&&instance>0&&
		ipcbus_view_int(ipcbus_view_get(row,"diskseq"),&diskseq)&&diskseq>0&&
		ipcbus_view_int(ipcbus_view_get(row,"size_bytes"),&size_bytes)&&
		size_bytes==16*BLOCK_SECTOR_SIZE,
		"block rows carry canonical identity, sequence, and capacity");
	int64_t generation=0;
	check(!property_int("/kernel/block","Generation",&generation)&&generation>0,
		"block root publishes a registry generation");
	int64_t blocks=0;
	check(!property_int("/kernel/devices","Blocks",&blocks)&&blocks==generation,
		"devices.Blocks follows the authoritative block generation");
	size_t len=0;
	char path[64]="/kernel/block/ipcbus-block";
	check(identity_method_ctx_caps(0, 1ULL<<NS_CAP_IPC_OWNER, path, "Rescan",
		NULL, 0, NULL, 0, NULL, &rlen) == EACCES,
		"block Rescan requires CAP_SYS_ADMIN");
	check(!ipcbus_kproperty_get(path,"Info",value,sizeof(value),&len,NULL)&&
		view_is_string(ipcbus_view_get(ipcbus_view_root(value,len,NULL),"name"),"ipcbus-block"),
		"block leaf Info is a typed inventory record");
	check(!ipcbus_kproperty_get(path,"Identity",value,sizeof(value),&len,NULL)&&
		ipcbus_view_int(ipcbus_view_get(ipcbus_view_root(value,len,NULL),
		"capacity_bytes"),&size_bytes)&&size_bytes==16*BLOCK_SECTOR_SIZE&&
		ipcbus_view_int(ipcbus_view_get(ipcbus_view_root(value,len,NULL),
		"diskseq"),&diskseq)&&diskseq>0,
		"block Identity is exposed as a framework property");
	int64_t mbr_signature=-1;
	check(!ipcbus_kproperty_get(path,"Identity",value,sizeof(value),&len,NULL)&&
		ipcbus_view_int(ipcbus_view_get(ipcbus_view_root(value,len,NULL),
		"mbr_disk_signature"),&mbr_signature)&&mbr_signature==0,
		"block Identity reports the MBR disk signature alongside partition geometry");
	check(!ipcbus_kproperty_get(path,"Media",value,sizeof(value),&len,NULL)&&
		ipcbus_view_bool(ipcbus_view_get(ipcbus_view_root(value,len,NULL),
		"supported"),&media_supported)&&media_supported,
		"block Media is exposed as a framework property");
	file*range_file=NULL,*read_file=NULL,*other_file=NULL;
	check(!file_open(NULL,&range_file,"/dev/ipcbus-block",FILE_RW),
		"open a writable block FD for range methods");
	check(!file_open(NULL,&read_file,"/dev/ipcbus-block",FILE_READ),
		"open a read-only block FD for range permission checks");
	if(range_file&&read_file){
		ipcbus_writer range_writer;
		const void*range_data;
		size_t range_len;
		static const char*const owner_methods[]={
			"ClaimRange","ReleaseRange","DowngradeRange","UpgradeRange"
		};
		for(size_t i=0;i<ARRAY_SIZE(owner_methods);i++)
			check(identity_method_lookup_caps(0,0,path,owner_methods[i],NULL,0,
				NULL,0,NULL,&rlen)==EACCES,
				"block range methods require CAP_IPC_OWNER");
		ipcbus_writer_init(&range_writer,NULL,0);
		ipcbus_write_map_begin(&range_writer);
		ipcbus_write_key(&range_writer,"instance");ipcbus_write_int(&range_writer,instance);
		ipcbus_write_key(&range_writer,"disk");ipcbus_write_fd(&range_writer,0);
		ipcbus_write_key(&range_writer,"start");ipcbus_write_int(&range_writer,0);
		ipcbus_write_key(&range_writer,"count");ipcbus_write_int(&range_writer,4);
		ipcbus_write_map_end(&range_writer);
		if(!range_writer.error)range_writer.error=ipcbus_writer_finish(&range_writer,
			&range_data,&range_len);
		check(!range_writer.error&&!identity_method_files_as(0,path,"ClaimRange",
			range_data,range_len,&range_file,1,&rlen),
			"ClaimRange uses the writable block FD");
		check(!file_open(NULL,&other_file,"/dev/ipcbus-block",FILE_RW),
			"open a second writable block FD while a partial range is claimed");
		check(!range_writer.error&&!identity_method_files_as(0,path,"DowngradeRange",
			range_data,range_len,&range_file,1,&rlen),
			"DowngradeRange converts the held claim");
		check(!range_writer.error&&!identity_method_files_as(0,path,"UpgradeRange",
			range_data,range_len,&range_file,1,&rlen),
			"UpgradeRange restores the held claim");
		check(!range_writer.error&&identity_method_files_as(0,path,"ClaimRange",
			range_data,range_len,&read_file,1,&rlen)==EBADF,
			"ClaimRange rejects a read-only block FD");
		check(other_file&&identity_method_files_as(0,path,"ReleaseRange",range_data,
			range_len,&other_file,1,&rlen)==ENOENT,
			"ReleaseRange rejects a different holder");
		check(!range_writer.error&&!identity_method_files_as(0,path,"ReleaseRange",
			range_data,range_len,&range_file,1,&rlen),
			"ReleaseRange releases the held claim");
		ipcbus_writer_fini(&range_writer);
	}
	if(other_file)file_close(other_file);
	if(read_file)file_close(read_file);
	if(range_file)file_close(range_file);
	ipcbus_writer w;
	const void*data;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,instance);
	ipcbus_write_key(&w,"value");ipcbus_write_bool(&w,true);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=identity_method(path,"SetReadOnly",data,len,&rlen);
	ipcbus_writer_fini(&w);
	check(!r,"SetReadOnly accepts the live block instance");
	bool read_only=false;
	check(!ipcbus_kproperty_get(path,"State",value,sizeof(value),&len,NULL)&&
		ipcbus_view_bool(ipcbus_view_get(ipcbus_view_root(value,len,NULL),"read_only"),&read_only)&&
		read_only,"block State publishes committed read-only state");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,instance);
	ipcbus_write_key(&w,"value");ipcbus_write_bool(&w,false);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=identity_method(path,"SetReadOnly",data,len,&rlen);
	ipcbus_writer_fini(&w);
	check(!r,"SetReadOnly restores writable state");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,instance+1);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=identity_method(path,"Flush",data,len,&rlen);
	ipcbus_writer_fini(&w);
	check(r==ESTALE,"block mutations reject a stale instance");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,instance);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=identity_method_as(1234,path,"Rescan",data,len,&rlen);
	check(r==EACCES,"partition Rescan rejects an unprivileged caller");
	ipcbus_writer_fini(&w);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,instance+1);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=identity_method(path,"Rescan",data,len,&rlen);
	check(r==ESTALE,"partition Rescan rejects a stale instance");
	ipcbus_writer_fini(&w);
	uint8_t sector[BLOCK_SECTOR_SIZE]={1};
	check(!blk_write(disk,0,sector,sizeof(sector)),"write through the block transport");
	block_objects_flush();
	int64_t writes=0;
	check(!ipcbus_kproperty_get(path,"Statistics",value,sizeof(value),&len,NULL)&&
		ipcbus_view_int(ipcbus_view_get(ipcbus_view_root(value,len,NULL),"write_ops"),&writes)&&
		writes>=1,"block statistics come from completed I/O");
	check(!identity_method(path,"Snapshot",NULL,0,&rlen)&&
		ipcbus_view_count(ipcbus_view_get(ipcbus_view_root(reply,rlen,NULL),"statistics"))>=6,
		"block Snapshot returns info, state, and statistics");
	for(unsigned attempt=0;attempt<100;attempt++){
		r=del_disk(disk);
		if(r!=EBUSY)break;
		task_msleep(10);
	}
	if(r)log_error("synthetic block removal returned %d",r);
	check(!r,"remove the synthetic block inventory fixture");
	if(!r)disk=NULL;
	block_objects_flush();
	check(ipcbus_kproperty_get(path,"Info",value,sizeof(value),&len,NULL)==ENOENT,
		"block removal retires the inventory leaf");
}

static void system_proc_formatter_tests(void){
	text_buffer text={0};
	check(!build_meminfo(&text)&&text.data&&
		strstr(text.data,"MemTotal:")&&strstr(text.data,"MemAvailable:")&&
		strstr(text.data,"SwapTotal:")&&
		!strstr(text.data,"KernelHeap:"),
		"proc meminfo is formatted from the system memory snapshot");
	free(text.data);text=(text_buffer){0};
	check(!build_filesystems(&text)&&text.data&&strstr(text.data,"nodev\tproc\n"),
		"proc filesystems preserves Linux nodev formatting");
	free(text.data);text=(text_buffer){0};
	check(!build_cpuinfo(&text)&&text.data&&strstr(text.data,"processor\t: 0")&&
		strstr(text.data,"model name\t: ")&&strstr(text.data,"Features\t: "),
		"proc cpuinfo is formatted from the CPU topology snapshot");
	free(text.data);text=(text_buffer){0};
	check(!build_interrupts(&text)&&text.data&&strstr(text.data,"CPU0"),
		"proc interrupts is formatted from the interrupt snapshot");
	free(text.data);text=(text_buffer){0};
	check(!build_uptime(&text)&&text.data&&strchr(text.data,' '),
		"proc uptime reports both Linux time columns");
	free(text.data);text=(text_buffer){0};
	check(!build_version(&text)&&text.data&&strstr(text.data,"Linux version "),
		"proc version follows Linux grammar");
	free(text.data);
}

static int system_memory_fixture_worker(void*data){
	bool*denied=data;
	system_memory sample;
	system_memory_get(&sample);
	*denied=system_memory_selftest_override(NULL)==EBUSY&&
		system_memory_selftest_override(&sample)==EBUSY;
	return 0;
}

typedef struct memory_hotplug_interleave{
	mm_page_hotplug*range;
	bool transitioned;
	unsigned int calls;
}memory_hotplug_interleave;

static bool memory_hotplug_test_phys(uintn_t*phys){
	memory_map item;
	uintn_t candidate;
	size_t count;
	if(!phys||VIRT_MEMORY_SIZE<PAGE_SIZE)return false;
	candidate=round_down(VIRT_MEMORY_SIZE-PAGE_SIZE,PAGE_SIZE);
	count=mm_get_phy_map_count();
	for(size_t index=count;index>0;index--){
		uintn_t end;
		if(!mm_get_phy_map_item(&item,MEM_UNKNOWN,index-1))return false;
		if(item.size>UINTN_MAX-item.base)return false;
		end=item.base+item.size;
		if(candidate>=end)break;
		if(item.base>=candidate+PAGE_SIZE)continue;
		candidate=round_down(item.base,PAGE_SIZE);
		if(candidate<PAGE_SIZE)return false;
		candidate-=PAGE_SIZE;
	}
	if(mm_phy_range_conflicts(candidate,PAGE_SIZE))return false;
	*phys=candidate;
	return true;
}

static void memory_hotplug_interleave_hook(void*data){
	memory_hotplug_interleave*interleave=data;
	interleave->calls++;
	if(interleave->range&&mm_page_hotplug_offline(interleave->range)==0)
		interleave->transitioned=true;
}

static int memory_total_worker(void*data){
	size_t*total=data;
	*total=mm_page_total_count();
	return 0;
}

static void system_memory_object_tests(void){
	system_memory live,memory;
	system_memory sample={
		.sample_ns=17,
		.total_bytes=512ULL*1024*1024,
		.free_bytes=64ULL*1024*1024,
		.have_available=true,
		.available_bytes=96ULL*1024*1024,
	};
	ipcbus_view view={0};
	int64_t value=0,total=0;
	bool denied=false;
	int code=-1;

	system_memory_get(&live);
	int r=system_memory_selftest_override(&sample);

	check(!r,"install a fixed system memory sample");
	if(r)return;
	system_memory_get(&memory);
	check(!system_property("Memory",&view)&&
		ipcbus_view_int(ipcbus_view_get(view,"total_bytes"),&total)&&
		total==(int64_t)memory.total_bytes&&
		ipcbus_view_int(ipcbus_view_get(view,"free_bytes"),&value)&&
		value==(int64_t)memory.free_bytes&&
		ipcbus_view_is_null(ipcbus_view_get(view,"buffers_bytes"))&&
		ipcbus_view_is_null(ipcbus_view_get(view,"slab_bytes")),
		"system Memory uses the same byte counters as procfs");
	task*worker=task_create_kernel_ex("memory-fixture",system_memory_fixture_worker,
		&denied,TASK_PRIORITY_DEFAULT,false);
	bool started=worker&&!task_start(worker);

	check(started&&!task_join(worker,&code)&&!code&&denied,
		"another task cannot replace or remove the memory sample");
	if(worker&&!started)task_free(worker);
	for(unsigned int i=0;i<2;i++){
		text_buffer text={0};
		char expected[96];
		int64_t sampled=0;

		sample.sample_ns++;
		sample.free_bytes+=PAGE_SIZE;
		check(!system_memory_selftest_override(&sample),
			"advance the controlled memory sample");
		check(!system_property("Memory",&view)&&
			ipcbus_view_int(ipcbus_view_get(view,"sample_ns"),&sampled)&&
			sampled==(int64_t)sample.sample_ns&&
			ipcbus_view_int(ipcbus_view_get(view,"free_bytes"),&value)&&
			value==(int64_t)sample.free_bytes,
			"lazy Memory getter observes the exact updated sample");
		int len=snprintf(expected,sizeof(expected),
			"MemTotal:       %8llu kB\nMemFree:        %8llu kB\n",
			(unsigned long long)(sample.total_bytes/1024),
			(unsigned long long)(sample.free_bytes/1024));

		check(len>0&&len<sizeof(expected)&&!build_meminfo(&text)&&text.data&&
			!strncmp(text.data,expected,(size_t)len),
			"proc meminfo formats the identical sample in KiB");
		free(text.data);
	}
	check(!system_memory_selftest_override(NULL),"remove the fixed memory sample");
	system_memory_get(&memory);
	check(memory.total_bytes==live.total_bytes&&memory.sample_ns!=sample.sample_ns,
		"memory accounting resumes live sampling after the fixture");
	{
		mm_page_counts before,after;
		system_memory snapshot;
		memory_hotplug_interleave interleave={0};
		memory_hotplug_interleave snapshot_interleave={0};
		mm_page_hotplug*range=NULL;
		uintn_t phys=0;
		size_t held=of_reserved_memory_held_pages();
		bool have_phys=memory_hotplug_test_phys(&phys);
		check(have_phys,"memory counter fixture finds an unused physical page");
		if(have_phys){
			range=mm_page_hotplug_register(phys,PAGE_SIZE);
			check(range!=NULL,"memory counter fixture registers one page");
		}
		/* no memory or linear mapping behind it: nothing may allocate it */
		if(range)mm_page_test_withhold(phys>>PAGE_SIZE_BITS,(phys>>PAGE_SIZE_BITS)+1);
		int online_r=range?mm_page_hotplug_online(range):-1;
		if(!range||online_r!=0){
			check(false,"memory counter fixture onlines one page");
		}else{
			mm_page_range_request request={
				.pages=1,.minimum=phys,.maximum=phys+PAGE_SIZE-1,
				.alignment_pages=1,.policy=MM_PAGE_RANGE_EXACT,
			};
			mm_page_range*claimed=mm_page_range_alloc(&request);
			check(!claimed,"the unbacked counter fixture page is not handed out");
			if(claimed)mm_page_range_unref(claimed);
			mm_page_counts_get(&before);
			interleave.range=range;
			mm_page_counts_set_test_hook(memory_hotplug_interleave_hook,&interleave);
			size_t worker_total=0;
			task*reader=task_create_kernel_ex("memory-total-reader",memory_total_worker,
				&worker_total,TASK_PRIORITY_DEFAULT,false);
			bool reader_started=reader&&!task_start(reader);
			int reader_code=-1;
			check(reader_started&&!task_join(reader,&reader_code)&&!reader_code&&
				worker_total==before.total,
				"an unrelated task reads the total page count");
			if(reader&&!reader_started)task_free(reader);
			check(!interleave.transitioned&&interleave.calls==0,
				"an unrelated task cannot consume the memory counter test hook");
			(void)mm_page_total_count();
			check(interleave.transitioned&&interleave.calls==1,
				"the installing task consumes the one-shot memory counter hook");
			mm_page_counts_set_test_hook(NULL,NULL);
			int reonline_r=mm_page_hotplug_online(range);
			check(reonline_r==0,"memory counter fixture onlines the page again");
			if(reonline_r==0){
				mm_page_counts_get(&before);
				snapshot_interleave.range=range;
				mm_page_counts_set_test_hook(memory_hotplug_interleave_hook,
					&snapshot_interleave);
				system_memory_snapshot(&snapshot);
				mm_page_counts_set_test_hook(NULL,NULL);
				mm_page_counts_get(&after);
				bool before_match=
					snapshot.total_bytes==(uint64_t)(before.total+held)*PAGE_SIZE&&
					snapshot.free_bytes==(uint64_t)before.free*PAGE_SIZE;
				bool after_match=
					snapshot.total_bytes==(uint64_t)(after.total+held)*PAGE_SIZE&&
					snapshot.free_bytes==(uint64_t)after.free*PAGE_SIZE;
				check(snapshot_interleave.transitioned?after_match:before_match,
					"memory snapshot samples one page-count instant across a hotplug change");
				check(snapshot_interleave.calls==
					(snapshot_interleave.transitioned?1U:0U),
					"the snapshot interleave hook is claimed exactly once");
			}
		}
		if(range){
			int offline_r=mm_page_hotplug_offline(range);
			check(offline_r==0||offline_r==EALREADY,
				"memory counter fixture leaves the page offline");
			int unregister_r=mm_page_hotplug_unregister(range);
			check(unregister_r==0,
				"memory counter fixture unregisters the offline page");
			if(!unregister_r)mm_page_test_withhold(0,0);
		}
	}
}

static int recv_reclaim_event(ipcbus_kconn*conn,int64_t*sequence,
	char*kind,size_t kind_size,int timeout_ms){
	struct ipcbus_recv_ent ent;
	size_t count;
	ipcbus_view view;
	const char*name;
	int r;
	if(!conn||!sequence||!kind||!kind_size)return EINVAL;
	r=ipcbus_kconn_recv(conn,NULL,0,&ent,1,timeout_ms,&count);
	if(r)return r;
	if(!count)return EAGAIN;
	if(ent.type!=IPCBUS_MSG_EVENT){r=EPROTO;goto out;}
	view=ipcbus_kconn_value(conn,&ent);
	name=ipcbus_view_string(ipcbus_view_get(view,"kind"),NULL);
	if(!name||!ipcbus_view_int(ipcbus_view_get(view,"seq"),sequence))r=EINVAL;
	else if(strlcpy(kind,name,kind_size)>=kind_size)r=ERANGE;
	else r=0;
out:
	if(ent.off!=IPCBUS_OFF_NONE)
		(void)ipcbus_kconn_recv(conn,&ent.handle,1,NULL,0,0,&count);
	return r;
}

static void system_app_reclaim_listener_tests(void){
#ifdef CONFIG_MM_SELFTEST
	const uint32_t flags=MM_ALLOC_RECLAIM|MM_ALLOC_OOM;
	ipcbus_kconn*property_conn=NULL,*event_conn=NULL;
	ipcbus_ksub*property_sub=NULL,*event_sub=NULL;
	ipcbus_view view;
	int64_t sequence=0;
	int64_t event_sequence=0;
	char kind[16]={0};
	mm_lmk_status status;

	mm_lmk_test_begin();
	mm_lmk_test_set_publishers(true);
	unsigned refreshes=system_app_reclaim_test_refreshes();
	mm_lmk_test_post_reclaim(0,flags,true,7,8,10,0);
	mm_lmk_test_run(7,8,10,100);
	mm_lmk_test_drain_publish();
	mm_lmk_status_get(&status);
	check(status.low&&status.sequence==1&&
		system_app_reclaim_test_refreshes()==refreshes,
		"an unwatched AppReclaim transition skips the property refresh");
	check(!ipcbus_kconn_create(0,&property_conn)&&
		!ipcbus_kconn_watch(property_conn,"/kernel/system","AppReclaim",1,
			&property_sub)&&
		!ipcbus_kconn_create(0,&event_conn)&&
		!ipcbus_kconn_subscribe(event_conn,"/kernel/system","AppReclaimEvents",
			2,&event_sub),
		"subscribe to AppReclaim state and events");
	if(property_conn)drain(property_conn);
	if(event_conn)drain(event_conn);
	check(!system_property("AppReclaim",&view)&&
		!strcmp(ipcbus_view_string(ipcbus_view_get(view,"level"),NULL),"low")&&
		ipcbus_view_int(ipcbus_view_get(view,"seq"),&sequence)&&sequence==1,
		"a new listener can resynchronize the current low sequence");

	unsigned listener_refreshes=system_app_reclaim_test_refreshes();
	mm_lmk_test_post_reclaim(0,flags,true,10,8,10,200);
	mm_lmk_test_drain_publish();
	if(property_conn)drain(property_conn);
	check(!system_property("AppReclaim",&view)&&
		!strcmp(ipcbus_view_string(ipcbus_view_get(view,"level"),NULL),"normal")&&
		ipcbus_view_int(ipcbus_view_get(view,"seq"),&sequence)&&sequence==2&&
		system_app_reclaim_test_refreshes()==listener_refreshes+1&&
		event_conn&&!recv_reclaim_event(event_conn,&event_sequence,kind,sizeof(kind),0)&&
		event_sequence==2&&!strcmp(kind,"normal"),
		"a subscribed event carries the property sequence and transition");
	if(event_conn)ipcbus_kconn_destroy(event_conn),event_conn=NULL,event_sub=NULL;
	if(property_conn)ipcbus_kconn_destroy(property_conn),property_conn=NULL,property_sub=NULL;

	mm_lmk_test_post_reclaim(0,flags,true,7,8,10,300);
	mm_lmk_test_run(7,8,10,400);
	mm_lmk_test_drain_publish();
	check(!system_property("AppReclaim",&view)&&
		!strcmp(ipcbus_view_string(ipcbus_view_get(view,"level"),NULL),"low")&&
		ipcbus_view_int(ipcbus_view_get(view,"seq"),&sequence)&&sequence==3,
		"low state remains current after the last listener leaves");
	check(!ipcbus_kconn_create(0,&property_conn)&&
		!ipcbus_kconn_watch(property_conn,"/kernel/system","AppReclaim",3,
			&property_sub)&&!ipcbus_kconn_create(0,&event_conn)&&
		!ipcbus_kconn_subscribe(event_conn,"/kernel/system","AppReclaimEvents",
			4,&event_sub),
		"rejoin after a listener-free state transition");
	if(property_conn)drain(property_conn);
	if(event_conn)drain(event_conn);
	check(!system_property("AppReclaim",&view)&&
		ipcbus_view_int(ipcbus_view_get(view,"seq"),&sequence)&&sequence==3&&
		!strcmp(ipcbus_view_string(ipcbus_view_get(view,"level"),NULL),"low")&&
		(!event_conn||recv_reclaim_event(event_conn,&sequence,kind,sizeof(kind),0)==EAGAIN),
		"property and sequence resync does not require a replayed event");
	if(event_conn)ipcbus_kconn_destroy(event_conn),event_conn=NULL,event_sub=NULL;
	if(property_conn)ipcbus_kconn_destroy(property_conn),property_conn=NULL,property_sub=NULL;

	mm_lmk_test_post_reclaim(0,flags,true,10,8,10,500);
	mm_lmk_test_drain_publish();
	check(!system_property("AppReclaim",&view)&&
		!strcmp(ipcbus_view_string(ipcbus_view_get(view,"level"),NULL),"normal")&&
		ipcbus_view_int(ipcbus_view_get(view,"seq"),&sequence)&&sequence==4,
		"normal state remains current without listeners");
	check(!ipcbus_kconn_create(0,&property_conn)&&
		!ipcbus_kconn_watch(property_conn,"/kernel/system","AppReclaim",5,
			&property_sub),
		"property-only rejoin reads the current sequence");
	if(property_conn)drain(property_conn);
	check(!system_property("AppReclaim",&view)&&
		!strcmp(ipcbus_view_string(ipcbus_view_get(view,"level"),NULL),"normal")&&
		ipcbus_view_int(ipcbus_view_get(view,"seq"),&sequence)&&sequence==4,
		"a property-only listener reads the latest normal sequence");
	if(property_conn)ipcbus_kconn_destroy(property_conn);
	mm_lmk_test_finish();
#else
	check(true,"LMK listener fixture requires MM selftests");
#endif
}

static void system_object_tests(void){
	kernel_identity identity;
	ipcbus_view view={0};
	size_t rlen=0;
	int64_t value=0,generation=0;

	system_memory_object_tests();
	system_identity_get(&identity);
	system_memory_formatter_tests();
	int64_t reclaim_number=0;
	const char*reclaim_level=NULL;
	check(!system_property("AppReclaim",&view)&&
		(reclaim_level=ipcbus_view_string(ipcbus_view_get(view,"level"),NULL))&&
		!strcmp(reclaim_level,"normal")&&
		ipcbus_view_int(ipcbus_view_get(view,"episode"),&reclaim_number)&&!reclaim_number&&
		ipcbus_view_int(ipcbus_view_get(view,"seq"),&reclaim_number)&&!reclaim_number,
		"system AppReclaim starts at a normal zeroed snapshot");
	unsigned reclaim_mode=0;
	check(!list_mode("/kernel/system","AppReclaim",IPCBUS_OBJ_PROPERTY,&reclaim_mode)&&
		reclaim_mode==0444&&
		!list_mode("/kernel/system","AppReclaimEvents",IPCBUS_OBJ_CHANNEL,&reclaim_mode)&&
		reclaim_mode==0444,
		"system AppReclaim state and events are read-only");
	check(!system_property("Uptime",&view)&&
		ipcbus_view_int(ipcbus_view_get(view,"uptime_ns"),&value)&&value>0&&
		(ipcbus_view_is_null(ipcbus_view_get(view,"idle_cpu_ns"))||
			(ipcbus_view_int(ipcbus_view_get(view,"idle_cpu_ns"),&value)&&value>=0)),
		"system Uptime reports ns and a Linux idle value");
	check(!system_property("Load",&view)&&
		ipcbus_view_int(ipcbus_view_get(view,"runnable"),&value)&&value>=0&&
		ipcbus_view_int(ipcbus_view_get(view,"tasks"),&value)&&value>0&&
		ipcbus_view_is_null(ipcbus_view_get(view,"load1"))&&
		ipcbus_view_is_null(ipcbus_view_get(view,"load5"))&&
		ipcbus_view_is_null(ipcbus_view_get(view,"load15")),
		"system Load avoids invented load averages");
	check(!system_property("Identity",&view)&&
		view_is_string(ipcbus_view_get(view,"nodename"),identity.nodename)&&
		view_is_string(ipcbus_view_get(view,"release"),identity.release)&&
		view_is_string(ipcbus_view_get(view,"build_id"),identity.build_id),
		"system Identity shares the uname snapshot");
	check(!system_property("Capabilities",&view)&&
		view_has_string(ipcbus_view_get(view,"methods"),"Snapshot")&&
		view_has_string(ipcbus_view_get(view,"methods"),"Sysrq")&&
		view_has_string(ipcbus_view_get(view,"methods"),"CancelRebootTimeout")&&
		view_has_string(ipcbus_view_get(view,"methods"),"SetRebootTimeout")&&
		view_has_string(ipcbus_view_get(view,"properties"),"RebootTimeout")&&
		view_has_string(ipcbus_view_get(view,"properties"),"AppReclaim")&&
		view_has_string(ipcbus_view_get(view,"channels"),"Changed")&&
		view_has_string(ipcbus_view_get(view,"channels"),"AppReclaimEvents")&&
		!view_has_string(ipcbus_view_get(view,"features"),"cpu_accounting")&&
		!view_has_string(ipcbus_view_get(view,"features"),"load_average"),
		"system capabilities advertise only measured features");
	check(!property_int("/kernel/system","Generation",&generation)&&generation>0,
		"system root publishes a state generation");
	check(!system_snapshot_call("CpuTopology",-1,64,NULL,&rlen),
		"system Snapshot enumerates CPU topology");
	ipcbus_view root=ipcbus_view_root(reply,rlen,NULL);
	ipcbus_view entries=ipcbus_view_get(root,"entries");
	ipcbus_view row=ipcbus_view_at(entries,0);
	int64_t count=0;
	check(ipcbus_view_int(ipcbus_view_get(root,"count"),&count)&&count>0&&
		ipcbus_view_count(entries)>0&&
		ipcbus_view_type(ipcbus_view_get(row,"threads"))==IPCBUS_TYPE_ARRAY&&
		ipcbus_view_string(ipcbus_view_get(row,"model"),NULL)&&
		ipcbus_view_type(ipcbus_view_get(row,"features"))==IPCBUS_TYPE_ARRAY,
		"CPU topology rows carry typed availability and model data");
	int64_t topology_generation=0;
	check(ipcbus_view_int(ipcbus_view_get(root,"generation"),&topology_generation)&&
		system_snapshot_call("CpuTopology",topology_generation+1,1,NULL,&rlen)==EAGAIN,
		"system Snapshot rejects a stale generation");
	check(system_snapshot_call("Bogus",-1,1,NULL,&rlen)==ENOENT,
		"system Snapshot rejects an unknown property");
	check(system_snapshot_call("",-1,1,NULL,&rlen)==EINVAL,
		"system Snapshot rejects a malformed request");
	check(!system_snapshot_call("CpuAccounting",-1,64,NULL,&rlen),
		"system Snapshot enumerates CPU accounting");
	root=ipcbus_view_root(reply,rlen,NULL);
	entries=ipcbus_view_get(root,"entries");
	check(ipcbus_view_count(entries)>0&&
		ipcbus_view_is_null(ipcbus_view_get(ipcbus_view_at(entries,0),"user_ns"))&&
		ipcbus_view_is_null(ipcbus_view_get(ipcbus_view_at(entries,0),"system_ns"))&&
		ipcbus_view_is_null(ipcbus_view_get(ipcbus_view_at(entries,0),"context_switches")),
		"CPU accounting leaves unmeasured fields NULL");
	check(!system_snapshot_call("Filesystems",-1,64,NULL,&rlen),
		"system Snapshot enumerates filesystem types");
	root=ipcbus_view_root(reply,rlen,NULL);
	entries=ipcbus_view_get(root,"entries");
	bool proc_found=false;
	for(size_t i=0;i<ipcbus_view_count(entries);i++){
		ipcbus_view candidate=ipcbus_view_at(entries,i);
		bool nodev=false;
		if(view_is_string(ipcbus_view_get(candidate,"name"),"proc")&&
			ipcbus_view_bool(ipcbus_view_get(candidate,"nodev"),&nodev)&&nodev)
			proc_found=true;
	}
	check(proc_found,"filesystem rows preserve Linux nodev semantics");
	check(!system_snapshot_call("Interrupts",-1,4,NULL,&rlen),
		"system Snapshot bounds interrupt rows");
	root=ipcbus_view_root(reply,rlen,NULL);
	entries=ipcbus_view_get(root,"entries");
	row=ipcbus_view_at(entries,0);
	size_t blob_len=0,ticks_count=0;
	const void*hwirq=ipcbus_view_blob(ipcbus_view_get(row,"hwirq"),&blob_len);
	ipcbus_view ticks=ipcbus_view_get(row,"scheduler_ticks");
	check(ipcbus_view_count(entries)>0&&hwirq&&blob_len==8&&
		ipcbus_view_count(ipcbus_view_get(row,"counts"))>=1&&
		ipcbus_view_type(ticks)==IPCBUS_TYPE_ARRAY&&
		(ticks_count=ipcbus_view_count(ticks))>0,
		"interrupt rows carry hwirq, counts, and scheduler ticks");
	ipcbus_view next=ipcbus_view_get(root,"next");
	if(!ipcbus_view_is_null(next)){
		int64_t next_generation=0;
		const char*cursor=ipcbus_view_string(ipcbus_view_get(next,"id"),NULL);
		check(ipcbus_view_int(ipcbus_view_get(next,"generation"),&next_generation)&&cursor&&
			!system_snapshot_call("Interrupts",next_generation,4,cursor,&rlen),
			"interrupt Snapshot resumes from its cursor");
	}
	system_sysrq_tests();
	system_reboot_timeout_armed_tests();
}

static void boot_object_tests(void){
	ipcbus_view view={0};
	unsigned int mode=0;
	int64_t monotonic=-1;
	check(!property_string("/kernel/boot","BootId",boot_id_first,sizeof(boot_id_first))&&
		!property_string("/kernel/boot","BootId",boot_id_second,sizeof(boot_id_second))&&
		strlen(boot_id_first)==36&&boot_id_first[8]=='-'&&boot_id_first[13]=='-'&&
		boot_id_first[18]=='-'&&boot_id_first[23]=='-'&&boot_id_first[14]=='4'&&
		strchr("89ab",boot_id_first[19])&&!strcmp(boot_id_first,boot_id_second),
		"boot BootId is a stable random UUID");
	check(!list_mode("/kernel/boot","CommandLine",IPCBUS_OBJ_PROPERTY,&mode)&&mode==0400,
		"raw command line is root-only from creation");
	check(!list_mode("/kernel/boot","Changed",IPCBUS_OBJ_CHANNEL,&mode)&&mode==0444,
		"boot objects publish the common Changed channel");
	cmdline_copy(boot_cmdline_saved,sizeof(boot_cmdline_saved));
	check(!property_string("/kernel/boot","CommandLine",boot_cmdline_raw,sizeof(boot_cmdline_raw))&&
		!strcmp(boot_cmdline_raw,cmdline_get()),
		"raw boot CommandLine matches the kernel command-line buffer");
	check(!property_string("/kernel/boot","CommandLinePublic",boot_cmdline_public,sizeof(boot_cmdline_public))&&
		strstr(boot_cmdline_public,"loglevel=6")&&
		strstr(boot_cmdline_public,"usb_gadget_functions=adb"),
		"public command line projects allowlisted boot arguments");
	cmdline_append(" ipcbus_public_secret=topsecret",31);
	check(!property_string("/kernel/boot","CommandLine",boot_cmdline_raw,sizeof(boot_cmdline_raw))&&
		!property_string("/kernel/boot","CommandLinePublic",boot_cmdline_public,sizeof(boot_cmdline_public))&&
		strstr(boot_cmdline_raw,"ipcbus_public_secret=topsecret")&&
		!strstr(boot_cmdline_public,"ipcbus_public_secret"),
		"raw command line never leaks into the public projection");
	cmdline_set(boot_cmdline_saved,strlen(boot_cmdline_saved));
	check(!object_property("/kernel/boot","BootTime",&view)&&
		ipcbus_view_int(ipcbus_view_get(view,"monotonic_ns"),&monotonic)&&monotonic==0,
		"boot time keeps the monotonic origin");
	check(!object_property("/kernel/boot","Mode",&view)&&
		ipcbus_view_string(view,NULL)&&*ipcbus_view_string(view,NULL),
		"boot mode reports the firmware entry path");
	check(!object_property("/kernel/boot","Firmware",&view)&&
		ipcbus_view_string(ipcbus_view_get(view,"type"),NULL),
		"firmware identity reports a typed source");
	check(!object_property("/kernel/boot","Capabilities",&view)&&
		view_has_string(ipcbus_view_get(view,"public_command_line_keys"),"loglevel")&&
		view_has_string(ipcbus_view_get(view,"properties"),"BootId"),
		"boot capabilities declare the public projection keys");
}

static int mount_method_status(const char *name, const void *request,
			       size_t request_len, uint32_t uid, uint64_t caps)
{
	ipcbus_method*m=NULL;
	perm_cred cred={.uid=uid,.caps=caps};
	security_subject_capture(task_current(),&cred.security);
	int32_t status=0;
	task*t=task_current();
	ipcbus_kcall kc={.req=request,.req_len=request_len,.kreply=reply,
		.cap=sizeof(reply),.cred=&cred};
	kc.who.uid=uid;
	kc.who.ruid=uid;
	kc.who.caps=caps;
	kc.who.initial_user_namespace=true;
	if(t)kc.who.pid=kc.who.tgid=t->pid;
	int r=ipcbus_call_lookup("/kernel/mounts",name,&cred,&m);
	if(!r){
		r=kmethod_invoke(m,&kc,&status);
		ipcbus_method_put(m);
	}
	if(r)return r;
	reply_len=kc.reply_len;
	return status<0?-status:0;
}

static void mount_object_tests(void){
	char path[IPCBUS_PATH_MAX];
	ipcbus_view view={0};
	int64_t schema=0,instance=0,generation=0,count=0;
	size_t used=0;
	task*self=task_current();
	uint64_t current_ns=filesystem_mount_namespace_current();
	check(current_ns&&snprintf(path,sizeof(path),"/kernel/mounts/%llu",
		(unsigned long long)current_ns)>0,
		"format the caller's mount namespace path");
	check(!object_property("/kernel/mounts","SchemaVersion",&view)&&
		ipcbus_view_int(view,&schema)&&schema==1,
		"mount root publishes schema version 1");
	ipcbus_writer w;
	const void*data;
	size_t len;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_map_end(&w);
	check(!ipcbus_writer_finish(&w,&data,&len)&&
		!call("/kernel/mounts","Self",data,len),
		"Self resolves the authenticated caller");
	ipcbus_writer_fini(&w);
	ipcbus_view self_reply=ipcbus_view_root(reply,reply_len,NULL);
	check(ipcbus_view_int(ipcbus_view_get(self_reply,"instance"),&instance)&&
		instance==(int64_t)current_ns&&
		view_is_string(ipcbus_view_get(self_reply,"path"),path),
		"the initial mount namespace has a real identity");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"pid");ipcbus_write_int(&w,self->pid);
	ipcbus_write_key(&w,"start_ns");ipcbus_write_int(&w,task_start_ns(self));
	ipcbus_write_map_end(&w);
	check(!ipcbus_writer_finish(&w,&data,&len)&&
		!call("/kernel/mounts","ForTask",data,len),
		"ForTask resolves a task instance");
	ipcbus_writer_fini(&w);
	self_reply=ipcbus_view_root(reply,reply_len,NULL);
	check(view_is_string(ipcbus_view_get(self_reply,"path"),path)&&
		ipcbus_view_int(ipcbus_view_get(self_reply,"instance"),&instance)&&
		instance==(int64_t)current_ns,
		"ForTask selects the caller's mount namespace");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"pid");ipcbus_write_int(&w,self->pid);
	ipcbus_write_key(&w,"start_ns");ipcbus_write_int(&w,task_start_ns(self)+1);
	ipcbus_write_map_end(&w);
	check(!ipcbus_writer_finish(&w, &data, &len) &&
		      mount_method_status("ForTask", data, len, 0,
					  NS_CAP_FULL) == ESRCH,
	      "ForTask rejects a stale task start identity");
	ipcbus_writer_fini(&w);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"pid");ipcbus_write_int(&w,self->pid);
	ipcbus_write_key(&w,"start_ns");ipcbus_write_int(&w,task_start_ns(self));
	ipcbus_write_map_end(&w);
	check(!ipcbus_writer_finish(&w, &data, &len) &&
		      mount_method_status("ForTask", data, len, 1234, 0) ==
			      EACCES,
	      "ForTask requires TaskRead of the selected task");
	uid_t saved_uid = self->uid, saved_euid = self->euid,
	      saved_suid = self->suid;
	self->uid = self->euid = self->suid = 4321;
	check(mount_method_status("ForTask", data, len, 0, 0) == EACCES,
	      "root without CAP_SYS_PTRACE cannot inspect another user's mount namespace");
	check(!mount_method_status("ForTask", data, len, 1234,
				   1ULL << NS_CAP_SYS_PTRACE),
	      "non-root CAP_SYS_PTRACE can inspect another user's mount namespace");
	self->uid = saved_uid;
	self->euid = saved_euid;
	self->suid = saved_suid;
	ipcbus_writer_fini(&w);
	check(!object_property(path,"Entries",&view)&&
		ipcbus_view_int(ipcbus_view_get(view,"generation"),&generation)&&
		ipcbus_view_int(ipcbus_view_get(view,"count"),&count)&&count>0,
		"mount Entries is a generation and count summary");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"property");ipcbus_write_string(&w,"Entries");
	ipcbus_write_key(&w,"generation");ipcbus_write_int(&w,generation);
	ipcbus_write_map_end(&w);
	check(!ipcbus_writer_finish(&w,&data,&len)&&
		!call(path,"Snapshot",data,len),
		"Snapshot returns the pinned mount list");
	ipcbus_writer_fini(&w);
	ipcbus_view entries=ipcbus_view_root(reply,reply_len,NULL);
	check((int64_t)ipcbus_view_count(entries)==count,
		"Snapshot count matches the Entries summary");
	filesystem_mount_record*records=NULL;
	size_t written=0,total=0;
	check(!filesystem_mount_namespace_snapshot(current_ns,
		NULL,0,&written,&total)&&total==(size_t)count,
		"mount snapshot and the bus summary describe the same table");
	if(total&&total<=SIZE_MAX/sizeof(*records)){
		records=malloc(total*sizeof(*records));
		if(records&&!filesystem_mount_namespace_snapshot(
			current_ns,records,total,&written,&total
		)){
			bool same=true;
			for(size_t i=0;i<written&&i<ipcbus_view_count(entries);i++){
				ipcbus_view e=ipcbus_view_at(entries,i);
				int64_t value=0,major_value=0,minor_value=0;
				const char*mountpoint=ipcbus_view_string(ipcbus_view_get(e,"mountpoint"),NULL);
				const char*source=ipcbus_view_string(ipcbus_view_get(e,"source"),NULL);
				const char*type=ipcbus_view_string(ipcbus_view_get(e,"fs_type"),NULL);
				const char*root=ipcbus_view_string(ipcbus_view_get(e,"root"),NULL);
				ipcbus_view options=ipcbus_view_get(e,"options");
				if(!ipcbus_view_int(ipcbus_view_get(e,"mount_id"),&value)||
					value!=(int64_t)records[i].mount_id||
					!ipcbus_view_int(ipcbus_view_get(e,"parent_id"),&value)||
					value!=(int64_t)records[i].parent_id||
					!mountpoint||strcmp(mountpoint,records[i].target)||
					!source||strcmp(source,records[i].source)||
					!type||strcmp(type,records[i].type)||
					!root||strcmp(root,records[i].root)||
					!ipcbus_view_int(ipcbus_view_get(e,"major"),&major_value)||
					major_value!=(int64_t)major(records[i].dev)||
					!ipcbus_view_int(ipcbus_view_get(e,"minor"),&minor_value)||
					minor_value!=(int64_t)minor(records[i].dev)||
					!ipcbus_view_string(ipcbus_view_at(options,0),NULL))
					same=false;
			}
			check(same,"bus mount rows match the shared mount record");
		}
		free(records);
	}
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"property");ipcbus_write_string(&w,"Entries");
	ipcbus_write_key(&w,"generation");ipcbus_write_int(&w,generation+1);
	ipcbus_write_map_end(&w);
	check(!ipcbus_writer_finish(&w,&data,&len)&&
		call(path,"Snapshot",data,len)==EAGAIN,
		"Snapshot rejects a different generation");
	ipcbus_writer_fini(&w);
	text_buffer text={0};
	check(!build_mounts(&text,true)&&text.len>0,
		"proc mountinfo uses the shared mount snapshot");
	size_t lines=0;
	for(size_t i=0;i<text.len;i++)if(text.data[i]=='\n')lines++;
	check(lines==(size_t)count,"proc mountinfo and bus entries have the same rows");
	free(text.data);
	char escaped[64];
	check(!filesystem_mount_escape(escaped,sizeof(escaped),"a b\tc\\d\n",&used)&&
		!strcmp(escaped,"a\\040b\\011c\\134d\\012"),
		"mount escaping is shared by every view");
	check(filesystem_mount_option_count(MS_RDONLY|MS_NOSUID,NULL)==2&&
		!filesystem_mount_option(MS_RDONLY|MS_NOSUID,NULL,0,path,sizeof(path))&&
		!strcmp(path,"ro")&&
		!filesystem_mount_option(MS_RDONLY|MS_NOSUID,NULL,1,path,sizeof(path))&&
		!strcmp(path,"nosuid"),
		"mount options come from the shared serializer");
}

static int task_method_status(
	const char*path,const char*name,const void*request,size_t request_len,uint32_t uid
){
	ipcbus_method*m=NULL;
	perm_cred cred={.uid=uid};
	security_subject_capture(task_current(),&cred.security);
	int32_t status=0;
	task*t=task_current();
	ipcbus_kcall kc={.req=request,.req_len=request_len,.kreply=reply,
		.cap=sizeof(reply),.cred=&cred};
	kc.who.uid=uid;
	kc.who.ruid=uid;
	kc.who.caps=cred.caps;
	kc.who.initial_user_namespace=true;
	if(t)kc.who.pid=kc.who.tgid=t->pid;
	int r=ipcbus_call_lookup(path,name,&cred,&m);
	if(!r){
		r=kmethod_invoke(m,&kc,&status);
		ipcbus_method_put(m);
	}
	if(r)return r;
	reply_len=kc.reply_len;
	return status<0?-status:0;
}

static int task_method_identity(const char*path,const char*name,
	const void*request,size_t request_len,uint32_t uid,pid_t pid,
	uint64_t bus,size_t*out_len){
	ipcbus_method*m=NULL;
	perm_cred cred={.uid=uid,.bus=bus,.caps=uid?0:NS_CAP_FULL};
	security_subject_capture(task_current(),&cred.security);
	int32_t status=0;
	ipcbus_kcall kc={.req=request,.req_len=request_len,.kreply=reply,
		.cap=sizeof(reply),.cred=&cred};
	ipcbus_kread read={.uid=uid,.pid=pid,.tgid=pid,.bus=bus,.kernel=!pid};
	read.ptrace=(task_ptrace_creds){.uid=uid,.euid=uid,.tgid=pid,
		.effective=uid?0:NS_CAP_FULL,.permitted=uid?0:NS_CAP_FULL,.valid=true};
	read.ptrace.security=cred.security;
	kc.read=&read;
	kc.who.uid=uid;
	kc.who.ruid=uid;
	kc.who.caps=cred.caps;
	kc.who.initial_user_namespace=true;
	kc.who.bus=bus;
	kc.who.pid=kc.who.tgid=pid;
	int r=ipcbus_call_lookup(path,name,&cred,&m);
	if(!r){
		r=kmethod_invoke(m,&kc,&status);
		ipcbus_method_put(m);
	}
	if(!r&&out_len){*out_len=kc.reply_len;reply_len=kc.reply_len;}
	return r?:status<0?-status:0;
}

static int property_read_as(const char*path,const char*name,
	const ipcbus_kread*read,ipcbus_view*out,size_t out_size){
	ipcbus_property*prop=NULL;
	ipcbus_pvalue*value=NULL;
	perm_cred cred={.uid=read->uid,.gid=read->gid,.bus=read->bus,
		.caps=read->uid?0:NS_CAP_FULL};
	security_subject_capture(task_current(),&cred.security);
	int r=ipcbus_property_lookup(path,name,&cred,PERM_READ,&prop,NULL);
	if(r)return r;
	r=ipcbus_property_refresh(prop,&value,read);
	if(!r&&value&&value->len<=out_size){
		memcpy(system_value,value->data,value->len);
		*out=ipcbus_view_root(system_value,value->len,NULL);
	}else if(!r)r=EMSGSIZE;
	if(value)ipcbus_pvalue_put(value);
	ipcbus_property_put(prop);
	return r;
}

typedef struct task_mm_hook_ctx{
	task*t;
	mm_struct*mm;
}task_mm_hook_ctx;

static void task_mm_swap_hook(void*priv){
	task_mm_hook_ctx*ctx=priv;
	if(!ctx||!ctx->t||!ctx->mm)return;
	sched_lock_acquire();
	ctx->t->mm=ctx->mm;
	sched_lock_release();
}

typedef struct task_maps_hook_ctx{
	task*t;
	mm_struct*mm;
	unsigned fired;
}task_maps_hook_ctx;

static void task_maps_stale_hook(void*priv){
	task_maps_hook_ctx*ctx=priv;
	if(!ctx||!ctx->t||!ctx->mm)return;
	ctx->fired++;
	sched_lock_acquire();
	ctx->t->mm=ctx->mm;
	sched_lock_release();
}

typedef struct task_cmdline_hook_ctx{
	task*t;
}task_cmdline_hook_ctx;

static void task_cmdline_swap_hook(void*priv){
	task_cmdline_hook_ctx*ctx=priv;
	char*next=malloc(6);
	char*old;
	if(!ctx||!ctx->t||!next)return;
	memcpy(next,"after",6);
	sched_lock_acquire();
	old=ctx->t->cmdline;
	ctx->t->cmdline=next;
	ctx->t->cmdline_len=5;
	sched_lock_release();
	free(old);
}

static int task_views_wake(void){
	ipcbus_writer w;
	const void*data;
	size_t len;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);ipcbus_write_map_end(&w);
	int r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=call("/kernel/task","Self",data,len);
	ipcbus_writer_fini(&w);
	return r;
}

typedef struct namespace_hold{
	completion release;
}namespace_hold;

static int namespace_idle_task(void*priv){
	namespace_hold*hold=priv;
	wait_for_completion(&hold->release);
	return 0;
}

static void namespace_hold_stop(task*t,namespace_hold*hold){
	if(!t)return;
	complete_all(&hold->release);
	task_join(t,NULL);
}

static void task_namespace_view_tests(task*self){
	task*child=NULL;
	nsproxy*base=NULL,*fresh=NULL;
	namespace_hold hold;
	char child_path[64],host_path[64];
	ipcbus_kread read={0};
	ipcbus_view view={0};
	pid_namespace*active=NULL;
	int64_t count=0,pid=0;
	bool started=false;
	int r;
	completion_init(&hold.release,"ipcbus-pidns-hold");
	child=task_create_kernel_ex("ipcbus-pidns",namespace_idle_task,&hold,
		TASK_PRIORITY_DEFAULT,false);
	if(!check(child!=NULL,"create a child PID namespace task"))return;
	base=task_nsproxy_get(child);
	if(!check(base!=NULL,"take the child namespace bundle"))goto out;
	if(!check(!nsproxy_clone(base,CLONE_NEWPID,&fresh),
	   "create a child PID namespace"))goto out;
	nsproxy_put(base);
	base=fresh;
	fresh=NULL;
	if(!check(!task_nsproxy_install(child,base),
	   "install the child PID namespace"))goto out;
	base=NULL;
	if(!check(!task_pid_ns_assign(child,self,0),
	   "assign namespace-relative PIDs to the child"))goto out;
	if(!check(!task_start(child),"start the child PID namespace task"))
		goto out;
	started=true;
	(void)task_views_wake();
	snprintf(child_path,sizeof(child_path),"/kernel/task/%d",(int)child->pid);
	snprintf(host_path,sizeof(host_path),"/kernel/task/%d",(int)self->pid);
	read=(ipcbus_kread){.uid=0,.pid=child->pid,.tgid=child->tgid};
	check(!property_read_as("/kernel/task","Count",&read,&view,
		sizeof(system_value))&&ipcbus_view_int(view,&count)&&count==1,
		"task Count follows the caller's PID namespace");
	r=task_method_identity("/kernel/task","ListPage",NULL,0,0,
		child->pid,0,&reply_len);
	ipcbus_view list=ipcbus_view_root(reply,reply_len,NULL);
	ipcbus_view list_entries=ipcbus_view_get(list,"entries");
	check(!r&&ipcbus_view_count(list_entries)==1&&
		ipcbus_view_string(ipcbus_view_get(ipcbus_view_at(list_entries,0),
		"path"),NULL)!=NULL,
		"task ListPage only lists tasks visible in that namespace");
	check(!property_read_as(child_path,"Identity",&read,&view,
		sizeof(system_value))&&
		ipcbus_view_int(ipcbus_view_get(view,"pid"),&pid)&&
		(active=pid_ns_active_get(child))&&
		pid==(int64_t)task_pid_nr(child,active),
		"task Identity reports the caller's namespace-relative PID");
	pid_ns_put(active);
	check(property_read_as(host_path,"Identity",&read,&view,
		sizeof(system_value))==ESRCH,
		"a direct host task path is not readable from a child namespace");
out:
	if(fresh)nsproxy_put(fresh);
	if(base)nsproxy_put(base);
	if(started)namespace_hold_stop(child,&hold);
	else if(child)task_free(child);
	if(started)(void)task_views_wake();
}

static task*mount_namespace_task(const char*name,uint64_t*id,
	namespace_hold*hold){
	task*child=task_create_kernel_ex(name,namespace_idle_task,hold,
		TASK_PRIORITY_DEFAULT,false);
	nsproxy*base=NULL,*fresh=NULL;
	if(!child)return NULL;
	base=task_nsproxy_get(child);
	if(!base||nsproxy_clone(base,CLONE_NEWNS,&fresh)||
	   task_nsproxy_install(child,fresh)){
		if(base)nsproxy_put(base);
		if(fresh)nsproxy_put(fresh);
		task_free(child);
		return NULL;
	}
	fresh=NULL;
	nsproxy_put(base);
	if(task_start(child)){
		task_free(child);
		return NULL;
	}
	if(filesystem_mount_namespace_of_task(child->pid,child->start_ns,id)){
		namespace_hold_stop(child,hold);
		return NULL;
	}
	return child;
}

static int mount_namespace_mount(task*owner,const char*name){
	task*self=task_current();
	nsproxy*base=task_nsproxy_get(self),*target=task_nsproxy_get(owner);
	file*dir=NULL;
	int r=EINVAL;
	if(base&&target&&!task_nsproxy_install(self,target)){
		target=NULL;
		if(!(r=file_open(NULL,&dir,"/usr/lib",FILE_READ)))
			r=filesystem_mount(dir,"tmpfs",name,NULL,NULL);
	}
	if(dir)file_unref(dir);
	if(target)nsproxy_put(target);
	if(base)task_nsproxy_install(self,base);
	return r;
}

static bool mount_snapshot_has_source(ipcbus_view entries,const char*path,
	const char*source){
	for(size_t i=0;i<ipcbus_view_count(entries);i++){
		ipcbus_view row=ipcbus_view_at(entries,i);
		const char*mountpoint=ipcbus_view_string(
			ipcbus_view_get(row,"mountpoint"),NULL);
		const char*row_source=ipcbus_view_string(
			ipcbus_view_get(row,"source"),NULL);
		if(mountpoint&&row_source&&!strcmp(mountpoint,path)&&
		   !strcmp(row_source,source))return true;
	}
	return false;
}

static void mount_namespace_view_tests(void){
	task*self=task_current(),*a=NULL,*b=NULL;
	namespace_hold hold_a,hold_b;
	uint64_t id_a=0,id_b=0;
	char path_a[64],path_b[64];
	ipcbus_kread read_a={.uid=0},read_b={.uid=0};
	ipcbus_view view={0};
	int64_t entries_a=0,entries_b=0,generation_a=0,generation_b=0;
	int r;
	completion_init(&hold_a.release,"ipcbus-mount-a-hold");
	completion_init(&hold_b.release,"ipcbus-mount-b-hold");
	a=mount_namespace_task("ipcbus-mount-a",&id_a,&hold_a);
	b=mount_namespace_task("ipcbus-mount-b",&id_b,&hold_b);
	if(!check(a&&b&&id_a&&id_b&&id_a!=id_b,
	   "create two distinct mount namespace tasks"))goto out;
	read_a.pid=read_a.tgid=a->pid;
	read_b.pid=read_b.tgid=b->pid;
	snprintf(path_a,sizeof(path_a),"/kernel/mounts/%llu",
		(unsigned long long)id_a);
	snprintf(path_b,sizeof(path_b),"/kernel/mounts/%llu",
		(unsigned long long)id_b);
	if(!check(!property_read_as(path_a,"Entries",&read_a,&view,
	   sizeof(system_value))&&ipcbus_view_int(
	   ipcbus_view_get(view,"count"),&entries_a)&&
	   !property_read_as(path_b,"Entries",&read_b,&view,
	   sizeof(system_value))&&ipcbus_view_int(
	   ipcbus_view_get(view,"count"),&entries_b),
	   "read each namespace through its own caller"))goto out;
	check(entries_a==entries_b,
		"cloned mount namespaces start with the same tree");
	check(!mount_namespace_mount(a,"ipcbus-ns-a"),
		"mount a private filesystem in the first namespace");
	check(!property_read_as(path_a,"Entries",&read_a,&view,
		sizeof(system_value))&&ipcbus_view_int(
		ipcbus_view_get(view,"count"),&generation_a)&&
		generation_a==entries_a+1,
		"the first namespace sees its own new mount");
	check(!property_read_as(path_b,"Entries",&read_b,&view,
		sizeof(system_value))&&ipcbus_view_int(
		ipcbus_view_get(view,"count"),&generation_b)&&
		generation_b==entries_b,
		"a sibling namespace keeps its independent mount tree");
	check(property_read_as(path_a,"Entries",&read_b,&view,
		sizeof(system_value))==EACCES&&
		property_read_as(path_b,"Entries",&read_a,&view,
		sizeof(system_value))==EACCES&&
		property_read_as(path_a,"Generation",&read_b,&view,
		sizeof(system_value))==EACCES,
		"a namespace object rejects a caller from another tree");
	ipcbus_writer w;
	const void*data;
	size_t len=0,reply_length=0;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"property");ipcbus_write_string(&w,"Entries");
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=task_method_identity(path_a,"Snapshot",data,len,0,a->pid,0,
		&reply_length);
	check(!r&&ipcbus_view_count(ipcbus_view_root(reply,reply_length,NULL))==
		(size_t)generation_a,
		"Snapshot reads the namespace named by the object");
	r=task_method_identity(path_b,"Snapshot",data,len,0,a->pid,0,
		&reply_length);
	check(r==EACCES,
		"Snapshot refuses a caller from another mount namespace");
	ipcbus_writer_fini(&w);
	(void)generation_b;
	if(!check(!property_read_as(path_b,"Generation",&read_b,&view,
	   sizeof(system_value))&&ipcbus_view_int(view,&generation_b),
	   "read the second namespace generation"))goto out;
	check(!mount_namespace_mount(b,"ipcbus-ns-b")&&
		!property_read_as(path_b,"Generation",&read_b,&view,
		sizeof(system_value))&&ipcbus_view_int(view,&generation_a)&&
		generation_a>generation_b,
		"Changed publishes a mount change in the affected namespace");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"property");ipcbus_write_string(&w,"Entries");
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=task_method_identity(path_a,"Snapshot",data,len,0,a->pid,0,
		&reply_length);
	check(!r&&mount_snapshot_has_source(
		ipcbus_view_root(reply,reply_length,NULL),"/usr/lib","ipcbus-ns-a"),
		"the first namespace retains its own mount after the sibling changes");
	if(!r)r=task_method_identity(path_b,"Snapshot",data,len,0,b->pid,0,
		&reply_length);
	check(!r&&mount_snapshot_has_source(
		ipcbus_view_root(reply,reply_length,NULL),"/usr/lib","ipcbus-ns-b"),
		"the second namespace reads its replacement mount");
	ipcbus_writer_fini(&w);
	namespace_hold_stop(a,&hold_a);a=NULL;
	namespace_hold_stop(b,&hold_b);b=NULL;
	selftest_wait_while(property_read_as(path_a,"Entries",&read_a,&view,
		sizeof(system_value))!=ENOENT||
		property_read_as(path_b,"Entries",&read_b,&view,
		sizeof(system_value))!=ENOENT)task_msleep(1);
	check(property_read_as(path_a,"Entries",&read_a,&view,
		sizeof(system_value))==ENOENT&&
		property_read_as(path_b,"Entries",&read_b,&view,
		sizeof(system_value))==ENOENT,
		"namespace teardown removes both mount objects");
	(void)self;
out:
	if(a)namespace_hold_stop(a,&hold_a);
	if(b)namespace_hold_stop(b,&hold_b);
}

static void task_object_tests(void){
	task*self=task_current();
	char path[64],value[128],saved[64],mount_path[64];
	int64_t count=0,generation=0,instance=0,start=0,nice=0,priority=0;
	ipcbus_view view={0};
	check(self!=NULL,"task objects need a current task");
	if(!self)return;
	snprintf(path,sizeof(path),"/kernel/task/%d",(int)self->pid);
	snprintf(mount_path,sizeof(mount_path),"/kernel/mounts/%llu",
		(unsigned long long)filesystem_mount_namespace_current());
	check(!object_property("/kernel/task","Count",&view)&&
		ipcbus_view_int(view,&count)&&count>0,
		"task root Count covers visible tasks");
	check(!object_property("/kernel/task","Generation",&view)&&
		ipcbus_view_int(view,&generation)&&generation>0,
		"task root publishes a registry generation");
	ipcbus_writer w;
	const void*data;
	size_t len;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_map_end(&w);
	check(!ipcbus_writer_finish(&w,&data,&len)&&
		!call("/kernel/task","Self",data,len),
		"task Self resolves the authenticated caller");
	ipcbus_writer_fini(&w);
	view=ipcbus_view_root(reply,reply_len,NULL);
	const char*self_path=ipcbus_view_string(ipcbus_view_get(view,"path"),NULL);
	check(self_path&&!strcmp(self_path,path)&&
		ipcbus_view_int(ipcbus_view_get(view,"start_ns"),&start)&&
		(uint64_t)start==task_start_ns(self)&&
		ipcbus_view_int(ipcbus_view_get(view,"instance"),&instance)&&
		(uint64_t)instance==task_instance(self),
		"task Self returns the canonical path and start identity");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"limit");ipcbus_write_int(&w,1);
	ipcbus_write_map_end(&w);
	check(!ipcbus_writer_finish(&w,&data,&len)&&
		!call("/kernel/task","ListPage",data,len),
		"task ListPage returns a bounded first page");
	ipcbus_writer_fini(&w);
	ipcbus_view page=ipcbus_view_root(reply,reply_len,NULL);
	ipcbus_view entries=ipcbus_view_get(page,"entries");
	const char*first=ipcbus_view_count(entries)?
		ipcbus_view_string(ipcbus_view_get(ipcbus_view_at(entries,0),"path"),NULL):NULL;
	char first_path[64];
	if(first)strlcpy(first_path,first,sizeof(first_path));
	ipcbus_view next=ipcbus_view_get(page,"next");
	check(ipcbus_view_count(entries)==1&&next.at&&!ipcbus_view_is_null(next)&&
		ipcbus_view_int(ipcbus_view_get(next,"generation"),&generation),
		"task ListPage gives a generation-bound cursor");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"limit");ipcbus_write_int(&w,1);
	ipcbus_write_key(&w,"cursor");
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"generation");ipcbus_write_int(&w,generation);
	ipcbus_write_key(&w,"id");
	const char*next_id=ipcbus_view_string(ipcbus_view_get(next,"id"),NULL);
	ipcbus_write_string(&w,next_id?: "0");
	ipcbus_write_map_end(&w);
	ipcbus_write_map_end(&w);
	check(!ipcbus_writer_finish(&w,&data,&len)&&
		!call("/kernel/task","ListPage",data,len),
		"task ListPage continues from a cursor");
	ipcbus_writer_fini(&w);
	page=ipcbus_view_root(reply,reply_len,NULL);
	entries=ipcbus_view_get(page,"entries");
	const char*second=ipcbus_view_count(entries)?
		ipcbus_view_string(ipcbus_view_get(ipcbus_view_at(entries,0),"path"),NULL):NULL;
	check(!second||strcmp(first_path,second),
		"task pages never repeat one identity");
	check(!object_property(path,"Identity",&view)&&
		ipcbus_view_int(ipcbus_view_get(view,"pid"),&count)&&count==self->pid&&
		ipcbus_view_int(ipcbus_view_get(view,"tgid"),&count)&&count==self->tgid&&
		ipcbus_view_int(ipcbus_view_get(view,"start_ns"),&start)&&
		(uint64_t)start==task_start_ns(self),
		"task Identity matches the task instance");
	strlcpy(saved,self->name?: "",sizeof(saved));
	check(!property_string(path,"Comm",value,sizeof(value))&&!strcmp(value,saved),
		"task Comm reads the current name");
	check(!object_property(path,"CommandLineInfo",&view)&&
		ipcbus_view_int(ipcbus_view_get(view,"bytes"),&count)&&count>=0,
		"task CommandLineInfo describes the exact argv length");
	check(!object_property(path,"Credentials",&view)&&
		ipcbus_view_int(ipcbus_view_get(view,"fsuid"),&count)&&
		ipcbus_view_get(view,"groups").at,
		"task Credentials expose all Linux id fields");
	check(!object_property(path,"State",&view)&&
		ipcbus_view_string(ipcbus_view_get(view,"state"),NULL)&&
		ipcbus_view_int(ipcbus_view_get(view,"threads"),&count)&&count>=1&&
		ipcbus_view_int(ipcbus_view_get(view,"priority"),&priority)&&
		ipcbus_view_int(ipcbus_view_get(view,"nice"),&nice),
		"task State reports scheduler and lifecycle fields");
	check(!object_property(path,"Accounting",&view)&&
		ipcbus_view_int(ipcbus_view_get(view,"rss_bytes"),&count)&&count>=0&&
		ipcbus_view_int(ipcbus_view_get(view,"vsize_bytes"),&count)&&count>=0,
		"task Accounting reports measured memory sizes");
	check(!object_property(path,"Mounts",&view)&&
		view_is_string(ipcbus_view_get(view,"path"),mount_path),
		"task Mounts references the shared namespace object");
	mm_struct*probe=mm_new(),*privileged=NULL;
	mm_struct*saved_mm=self->mm;
	uintn_t address=0,secret_address=0;
	if(check(probe!=NULL,"prepare a task address space probe")){
		check(!mm_map_area_unmapped(probe,0x10000000,PAGE_SIZE,
			VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0,&address)&&
			address&&
			!mm_write_user(probe,address,"0123456789abcdef",16),
			"map and fill a probe page");
		privileged=mm_new();
		check(privileged&&
			!mm_map_area_unmapped(privileged,0x20000000,PAGE_SIZE,
			VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0,
			&secret_address)&&secret_address&&
			!mm_write_user(privileged,secret_address,"privileged",10),
			"map and fill the replacement address space");
		sched_lock_acquire();
		self->mm=probe;
		sched_lock_release();
		check(!object_property(path,"Maps",&view)&&
			ipcbus_view_int(ipcbus_view_get(view,"count"),&count)&&count==1,
			"task Maps is a generation and count summary");
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"property");ipcbus_write_string(&w,"Maps");
		ipcbus_write_key(&w,"start_ns");ipcbus_write_int(&w,task_start_ns(self));
		ipcbus_write_map_end(&w);
		check(!ipcbus_writer_finish(&w,&data,&len)&&
			!call(path,"Snapshot",data,len),
			"task Maps Snapshot returns the pinned rows");
		ipcbus_writer_fini(&w);
		ipcbus_view maps=ipcbus_view_root(reply,reply_len,NULL);
		const char*map_path=ipcbus_view_count(maps)?
			ipcbus_view_string(ipcbus_view_get(ipcbus_view_at(maps,0),"path"),NULL):NULL;
		check(ipcbus_view_count(maps)==1&&(!map_path||!map_path[0]),
			"anonymous map rows carry a null path");
		{
			/* Force the ESTALE window: the mm is replaced between the
			 * snapshot and its current-mm recheck.  The Maps read must
			 * release its rows array on that error. */
			unsigned before=task_maps_rows_outstanding();
			task_maps_hook_ctx stale={.t=self,.mm=privileged};
			task_objects_test_set_maps_hook(task_maps_stale_hook,&stale);
			(void)object_property(path,"Maps",&view);
			task_objects_test_set_maps_hook(NULL,NULL);
			sched_lock_acquire();
			self->mm=probe;
			sched_lock_release();
			check(stale.fired>0,"the Maps getter ran with a stale mm");
			check(task_maps_rows_outstanding()==before,
				"ESTALE Maps read releases its snapshot rows");
		}
		{
			proc_node bound={
				.pid=self->pid,.pid_ns=pid_ns_initial(),.task=self,.mm=probe,
			};
			mm_struct*held;
			held=proc_mm_ref_current(&bound);
			check(held==probe,
				"procfs accepts a captured mm while the task still uses it");
			if(held)mm_unref(held);
			sched_lock_acquire();
			self->mm=privileged;
			sched_lock_release();
			held=proc_mm_ref_current(&bound);
			check(!held,
				"procfs rejects a captured mm after the task mm is replaced");
			if(held)mm_unref(held);
			sched_lock_acquire();
			self->mm=probe;
			sched_lock_release();
		}
		mm_write_user(probe,address+PAGE_SIZE-8,"ABCDEFGH",8);
		uintn_t blob_address=address+PAGE_SIZE-8;
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"start_ns");ipcbus_write_int(&w,task_start_ns(self));
		ipcbus_write_key(&w,"address");
		ipcbus_write_blob(&w,&blob_address,sizeof(blob_address));
		ipcbus_write_key(&w,"length");ipcbus_write_int(&w,32);
		ipcbus_write_map_end(&w);
		check(!ipcbus_writer_finish(&w,&data,&len)&&
			!call(path,"ReadMemory",data,len),
			"task ReadMemory copies a readable prefix");
		ipcbus_writer_fini(&w);
		view=ipcbus_view_root(reply,reply_len,NULL);
		size_t got=0;
		const void*bytes=ipcbus_view_blob(ipcbus_view_get(view,"bytes"),&got);
		check(bytes&&got==8&&
			!memcmp(bytes,"ABCDEFGH",8)&&
			ipcbus_view_int(ipcbus_view_get(view,"completed_bytes"),&count)&&
			count==(int64_t)got,
			"task ReadMemory reports a partial page copy explicitly");
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"start_ns");ipcbus_write_int(&w,task_start_ns(self));
		ipcbus_write_key(&w,"address");
		ipcbus_write_blob(&w,&blob_address,sizeof(blob_address));
		ipcbus_write_key(&w,"length");ipcbus_write_int(&w,16);
		ipcbus_write_map_end(&w);
		check(!ipcbus_writer_finish(&w,&data,&len)&&
			task_method_status(path,"ReadMemory",data,len,1234)==EACCES,
			"task ReadMemory denies a different uid");
		ipcbus_writer_fini(&w);
		if(privileged){
			uid_t saved_uid=self->uid,saved_euid=self->euid,
				saved_suid=self->suid;
			task_mm_hook_ctx hook={.t=self,.mm=privileged};
			sched_lock_acquire();
			self->uid=self->euid=self->suid=1234;
			sched_lock_release();
			__atomic_store_n(&privileged->nondumpable,true,
				__ATOMIC_RELEASE);
			task_objects_test_set_mm_hook(task_mm_swap_hook,&hook);
			ipcbus_writer_init(&w,NULL,0);
			ipcbus_write_map_begin(&w);
			ipcbus_write_key(&w,"start_ns");
			ipcbus_write_int(&w,task_start_ns(self));
			ipcbus_write_key(&w,"address");
			ipcbus_write_blob(&w,&secret_address,
				sizeof(secret_address));
			ipcbus_write_key(&w,"length");ipcbus_write_int(&w,8);
			ipcbus_write_map_end(&w);
			check(!ipcbus_writer_finish(&w,&data,&len)&&
				task_method_identity(path,"ReadMemory",data,len,1234,
				self->pid,0,NULL)==EACCES,
				"ReadMemory rechecks the mm it actually holds");
			ipcbus_writer_fini(&w);
			task_objects_test_set_mm_hook(NULL,NULL);
			sched_lock_acquire();
			self->mm=saved_mm;
			self->uid=saved_uid,self->euid=saved_euid;
			self->suid=saved_suid;
			sched_lock_release();
		}
		{
			char*old_cmdline,*before=malloc(7);
			size_t old_len;
			task_cmdline_hook_ctx hook={.t=self};
			if(before)memcpy(before,"before",7);
			sched_lock_acquire();
			old_cmdline=self->cmdline,old_len=self->cmdline_len;
			self->cmdline=before,self->cmdline_len=6;
			sched_lock_release();
			task_objects_test_set_cmdline_hook(task_cmdline_swap_hook,&hook);
			ipcbus_kread read={.uid=1234,.pid=self->pid,
				.tgid=self->tgid};
			size_t cmd_line_len=0;
			const void*cmd_line=NULL;
			check(before&&
				!property_read_as(path,"CommandLine",&read,&view,
				sizeof(system_value))&&
				(cmd_line=ipcbus_view_blob(view,&cmd_line_len))&&
				cmd_line_len==6&&!memcmp(cmd_line,"before",6),
				"CommandLine serializes an owned copy across replacement");
			task_objects_test_set_cmdline_hook(NULL,NULL);
			sched_lock_acquire();
			before=self->cmdline;
			self->cmdline=old_cmdline,self->cmdline_len=old_len;
			sched_lock_release();
			free(before);
		}
		sched_lock_acquire();
		self->mm=saved_mm;
		sched_lock_release();
	}
	if(privileged)mm_unref(privileged);
	if(probe)mm_unref(probe);
	size_t register_len=0;
	check(ipcbus_kproperty_get(path,"Registers",system_value,sizeof(system_value),
		&register_len,NULL)==EBUSY,
		"running task Registers refuse a stopped-only snapshot");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"start_ns");ipcbus_write_int(&w,task_start_ns(self));
	ipcbus_write_key(&w,"value");ipcbus_write_string(&w,"ipcbus-task");
	ipcbus_write_map_end(&w);
	check(!ipcbus_writer_finish(&w,&data,&len)&&
		!call(path,"SetComm",data,len),
		"SetComm replaces the caller's own task name");
	ipcbus_writer_fini(&w);
	check(!property_string(path,"Comm",value,sizeof(value))&&
		!strcmp(value,"ipcbus-task"),
		"a task name change is published through the same state");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"start_ns");ipcbus_write_int(&w,task_start_ns(self));
	ipcbus_write_key(&w,"value");ipcbus_write_string(&w,saved);
	ipcbus_write_map_end(&w);
	(void)ipcbus_writer_finish(&w,&data,&len);
	(void)call(path,"SetComm",data,len);
	ipcbus_writer_fini(&w);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"start_ns");ipcbus_write_int(&w,task_start_ns(self));
	ipcbus_write_key(&w,"signal");ipcbus_write_int(&w,0);
	ipcbus_write_map_end(&w);
	check(!ipcbus_writer_finish(&w,&data,&len)&&
		!call(path,"Signal",data,len),
		"Signal 0 checks permission without posting");
	ipcbus_writer_fini(&w);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"start_ns");ipcbus_write_int(&w,task_start_ns(self)+1);
	ipcbus_write_key(&w,"signal");ipcbus_write_int(&w,0);
	ipcbus_write_map_end(&w);
	check(!ipcbus_writer_finish(&w,&data,&len)&&
		task_method_status(path,"Signal",data,len,0)==ESTALE,
		"task methods reject a stale start identity instead of PID reuse");
	ipcbus_writer_fini(&w);
	task_namespace_view_tests(self);
}

static ipcbus_view log_read_page(int64_t after,int64_t limit,size_t*len){
	ipcbus_writer w;
	const void*data;
	size_t request_len;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	if(after>=0){
		ipcbus_write_key(&w,"after");ipcbus_write_int(&w,after);
	}
	if(limit){
		ipcbus_write_key(&w,"limit");ipcbus_write_int(&w,limit);
	}
	ipcbus_write_map_end(&w);
	int r=ipcbus_writer_finish(&w,&data,&request_len);
	if(!r)r=identity_method("/kernel/log","Read",data,request_len,len);
	ipcbus_writer_fini(&w);
	return r?(ipcbus_view){0}:ipcbus_view_root(reply,*len,NULL);
}

static ipcbus_view log_find_record(ipcbus_view page,int64_t sequence){
	ipcbus_view records=ipcbus_view_get(page,"records");
	for(size_t i=0;i<ipcbus_view_count(records);i++){
		ipcbus_view record=ipcbus_view_at(records,i);
		int64_t value;
		if(ipcbus_view_int(ipcbus_view_get(record,"sequence"),&value)&&value==sequence)
			return record;
	}
	return (ipcbus_view){0};
}

static int log_dyndbg_page(size_t offset,size_t limit,int64_t *generation,
	size_t*total,size_t*next,bool*more,ipcbus_view*entries
){
	ipcbus_writer w;
	const void*data;
	size_t len,reply_len=0;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"offset");ipcbus_write_int(&w,(int64_t)offset);
	ipcbus_write_key(&w,"limit");ipcbus_write_int(&w,(int64_t)limit);
	if (*generation) {
		ipcbus_write_key(&w, "generation");
		ipcbus_write_int(&w, *generation);
	}
	ipcbus_write_map_end(&w);
	int r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=identity_method("/kernel/log","ReadDynamicDebug",data,len,&reply_len);
	ipcbus_writer_fini(&w);
	if(r)return r;
	if (reply_len > IPCBUS_LIST_PAGE_BYTES)
		return EMSGSIZE;
	ipcbus_view page=ipcbus_view_root(reply,reply_len,NULL);
	(void)ipcbus_view_int(ipcbus_view_get(page, "generation"), generation);
	int64_t got_offset,got_total,got_next;
	if(!ipcbus_view_int(ipcbus_view_get(page,"offset"),&got_offset)||
		!ipcbus_view_int(ipcbus_view_get(page,"total"),&got_total)||
		got_offset<0||got_total<0||(uint64_t)got_offset!=offset)
		return EBADMSG;
	*entries=ipcbus_view_get(page,"entries");
	if(ipcbus_view_type(*entries)!=IPCBUS_TYPE_ARRAY||
		ipcbus_view_count(*entries)>limit)return EBADMSG;
	*total=(size_t)got_total;
	ipcbus_view cursor=ipcbus_view_get(page,"next");
	*more=!ipcbus_view_is_null(cursor);
	if(*more){
		if(!ipcbus_view_int(cursor,&got_next)||got_next<0)return EBADMSG;
		*next=(size_t)got_next;
		if(*next!=offset+ipcbus_view_count(*entries)||*next> *total)return EBADMSG;
	}else{
		*next=0;
		if(offset+ipcbus_view_count(*entries)!=*total)return EBADMSG;
	}
	return 0;
}

static int log_dyndbg_set(const char*query,size_t*changed){
	ipcbus_writer w;
	const void*data;
	size_t len,reply_len=0;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"query");ipcbus_write_string(&w,query);
	ipcbus_write_map_end(&w);
	int r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=identity_method("/kernel/log","SetDynamicDebug",data,len,&reply_len);
	ipcbus_writer_fini(&w);
	if(r)return r;
	ipcbus_view reply_view=ipcbus_view_root(reply,reply_len,NULL);
	int64_t count;
	if(!ipcbus_view_int(ipcbus_view_get(reply_view,"changed"),&count)||count<0)return EBADMSG;
	if(changed)*changed=(size_t)count;
	return 0;
}

static void log_dyndbg_cursor_test(void)
{
	dyndbg_site site = {
		.file = __FILE__, .function = __func__, .line = __LINE__,
		.format = "dyndbg cursor mutation fixture",
	};
	int64_t generation = 0;
	size_t next, total;
	bool more;
	ipcbus_view entries;
	int r;

	r = log_dyndbg_page(0, 1, &generation, &total, &next, &more, &entries);
	if (!check(!r && more, "ReadDynamicDebug starts a listing"))
		return;
	r = dyndbg_register_module("dyndbg-cursor-selftest", &site, 1);
	if (!check(!r, "register a module between dynamic debug page reads"))
		return;
	r = log_dyndbg_page(next, 1, &generation, &total, &next, &more, &entries);
	check(r == ESTALE, "ReadDynamicDebug rejects a cursor after module registration");
	generation = 0;
	r = log_dyndbg_page(0, 1, &generation, &total, &next, &more, &entries);
	dyndbg_unregister_module(&site, 1);
	if (!check(!r && more, "ReadDynamicDebug restarts at the first page"))
		return;
	r = log_dyndbg_page(next, 1, &generation, &total, &next, &more, &entries);
	check(r == ESTALE, "ReadDynamicDebug rejects a cursor after module removal");
}

static int log_dyndbg_query_record(const log_record_info *record, void *data)
{
	bool *leaked = data;

	if (record->level < LOG_DEBUG &&
	    strstr(record->message, "module dyndbg-log-level-selftest"))
		*leaked = true;
	return 0;
}

static void log_dyndbg_level_test(void)
{
	log_state state;
	size_t count, lost;
	bool leaked = false;
	int r;
	log_level saved = log_level_get();

	log_state_get(&state);
	if (log_level_set(LOG_DEBUG)) {
		check(false, "enable DEBUG for dynamic debug query logging");
		return;
	}
	r = log_dyndbg_set("module dyndbg-log-level-selftest +p", NULL);
	check(!r, "SetDynamicDebug accepts a valid query at INFO");
	r = log_records_after(state.next_sequence - 1, true, 256,
			      log_dyndbg_query_record, &leaked, &count, &lost, NULL);
	check(!r && !leaked, "SetDynamicDebug keeps query text at DEBUG");
	(void)log_level_set(saved);
}

static __attribute__((noinline)) void log_dyndbg_tests(void){
	int64_t generation = 0;
	size_t changed=0;
	log_dyndbg_cursor_test();
	log_dyndbg_level_test();
	int r=log_dyndbg_set("file *dyndbg-selftest.c func dyndbg_* line 123-124 "
		"module dyndbg-selftest format test =p",&changed);
	check(!r&&changed>0,"SetDynamicDebug applies a complete query");
	check(log_dyndbg_set("file *dyndbg-selftest.c +x",NULL)==EINVAL,
		"invalid SetDynamicDebug queries are rejected atomically");
	size_t offset=0,total=0,rows=0,listing_bytes=0,pages=0;
	bool more=true,found_test_site=false;
	while(!r&&more){
		ipcbus_view entries;
		size_t next,page_total;
		r = log_dyndbg_page(offset, IPCBUS_LIST_PAGE_MAX, &generation,
				     &page_total, &next, &more, &entries);
		if(r)break;
		if(!pages)total=page_total;
		if(total!=page_total){r=EAGAIN;break;}
		pages++;
		for(size_t i=0;i<ipcbus_view_count(entries);i++){
			size_t row_len=0;
			const char*row=ipcbus_view_string(ipcbus_view_at(entries,i),&row_len);
			if(!row){r=EBADMSG;break;}
			rows++;listing_bytes+=row_len+1U;
			if(strstr(row,"[dyndbg-selftest]dyndbg_test =p"))found_test_site=true;
		}
		if(more)offset=next;
	}
	bool complete = !r && found_test_site && rows == total && pages > 1 &&
		rows >= 900U && listing_bytes > IPCBUS_PROPERTY_MAX;
	if (!complete)
		log_error("dyndbg pages: err=%d rows=%zu total=%zu pages=%zu bytes=%zu test=%u",
			  r, rows, total, pages,
			  listing_bytes, found_test_site ? 1U : 0U);
	check(complete,
		"ReadDynamicDebug returns every site across bounded pages beyond 64 KiB");
	check(!log_dyndbg_set("file *dyndbg-selftest.c -p",NULL),
		"SetDynamicDebug disables the test site");
}

static void log_object_tests(void){
	ipcbus_view view;
	int64_t value;
	unsigned mode=0;
	check(!object_property("/kernel/log","State",&view)&&
		ipcbus_view_int(ipcbus_view_get(view,"oldest_sequence"),&value)&&value>0&&
		ipcbus_view_int(ipcbus_view_get(view,"next_sequence"),&value)&&value>0&&
		ipcbus_view_int(ipcbus_view_get(view,"dropped_records"),&value)&&value>=0&&
		ipcbus_view_int(ipcbus_view_get(view,"capacity_bytes"),&value)&&value==LOG_MAX_USAGE,
		"log State is a typed retained-ring summary");
	check(!list_mode("/kernel/log","State",IPCBUS_OBJ_PROPERTY,&mode)&&mode==0400&&
		!list_mode("/kernel/log","Read",IPCBUS_OBJ_METHOD,&mode)&&mode==0500&&
		!list_mode("/kernel/log","Follow",IPCBUS_OBJ_METHOD,&mode)&&mode==0500,
		"log state and streams are root or explicitly granted only");
	check(!list_mode("/kernel/log","ReadDynamicDebug",IPCBUS_OBJ_METHOD,&mode)&&mode==0500&&
		!list_mode("/kernel/log","SetDynamicDebug",IPCBUS_OBJ_METHOD,&mode)&&mode==0500,
		"dynamic debug methods are root-only");
	check(!property_int("/kernel/log","Level",&value)&&value==LOG_INFO,
		"log Level publishes the live threshold");
	ipcbus_writer w;
	const void*data;
	size_t len;
	int32_t status=0;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_map_end(&w);
	if (!ipcbus_writer_finish(&w, &data, &len)) {
		size_t result_len;

		check(identity_method_ctx_caps(0, 0, "/kernel/log", "Read",
					       data, len, NULL, 0, NULL,
					       &result_len) == EACCES,
		      "root without CAP_SYSLOG cannot read the log object");
		check(!identity_method_ctx_caps(
			      1234, 1ULL << NS_CAP_SYSLOG, "/kernel/log",
			      "Read", data, len, NULL, 0, NULL, &result_len),
		      "non-root CAP_SYSLOG can read the log object");
	}
	ipcbus_writer_fini(&w);
	ipcbus_writer_init(&w, NULL, 0);
	ipcbus_write_int(&w,LOG_DEBUG);
	int r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kproperty_write("/kernel/log","Level",data,len,0,&status);
	ipcbus_writer_fini(&w);
	check(!r&&status>=0&&!property_int("/kernel/log","Level",&value)&&value==LOG_DEBUG,
		"a reviewed Level write commits through the logging core");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_int(&w,LOG_INFO);
	(void)ipcbus_writer_finish(&w,&data,&len);
	(void)ipcbus_kproperty_write("/kernel/log","Level",data,len,0,&status);
	ipcbus_writer_fini(&w);
	log_dyndbg_tests();
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"facility");ipcbus_write_int(&w,1);
	ipcbus_write_key(&w,"level");ipcbus_write_int(&w,LOG_INFO);
	ipcbus_write_key(&w,"message");ipcbus_write_string(&w,"ipcbus-log-row");
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=identity_method("/kernel/log","Write",data,len,&reply_len);
	ipcbus_writer_fini(&w);
	ipcbus_view written=ipcbus_view_root(reply,reply_len,NULL);
	int64_t sequence=0;
	check(!r&&ipcbus_view_int(ipcbus_view_get(written,"sequence"),&sequence)&&sequence>0,
		"log Write records the authenticated caller and returns a sequence");
	ipcbus_view page=log_read_page(sequence-1,16,&reply_len);
	ipcbus_view record=log_find_record(page,sequence);
	const void*message;
	size_t message_len=0;
	ipcbus_view fields=ipcbus_view_get(record,"fields");
	const char*pid=fields.at?ipcbus_view_string(ipcbus_view_get(fields,"pid"),NULL):NULL;
	check(record.at&&ipcbus_view_int(ipcbus_view_get(record,"facility"),&value)&&value==1&&
		ipcbus_view_int(ipcbus_view_get(record,"level"),&value)&&value==LOG_INFO&&
		(message=ipcbus_view_blob(ipcbus_view_get(record,"message"),&message_len))&&
		message_len==14&&!memcmp(message,"ipcbus-log-row",14)&&pid,
		"log Read returns the committed structured record with caller fields");
	ipcbus_view first=log_read_page(sequence-1,1,&reply_len);
	ipcbus_view again=log_read_page(sequence-1,1,&reply_len);
	check(log_find_record(first,sequence).at&&log_find_record(again,sequence).at,
		"Read is non-consuming and independent cursors see the same record");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"after");ipcbus_write_int(&w,sequence-1);
	ipcbus_write_key(&w,"typo");ipcbus_write_bool(&w,true);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=identity_method("/kernel/log","Read",data,len,&reply_len);
	ipcbus_writer_fini(&w);
	check(r==EINVAL,"log Read rejects unknown mutation keys");
	file*kmsg=NULL;
	if(!file_open(NULL,&kmsg,"/dev/kmsg",FILE_WRITE)){
		static const char line[]="<6>ipcbus-kmsg-row\n";
		size_t wrote=0;
		check(!file_write(kmsg,line,sizeof(line)-1,&wrote)&&wrote==sizeof(line)-1,
			"/dev/kmsg and log Write share the same ring and priority prefix");
		file_close(kmsg);
	}else check(false,"open /dev/kmsg for the shared-ring test");
	page=log_read_page(sequence,32,&reply_len);
	bool found_kmsg=false;
	ipcbus_view records=ipcbus_view_get(page,"records");
	for(size_t i=0;i<ipcbus_view_count(records);i++){
		ipcbus_view candidate=ipcbus_view_at(records,i);
		const void*text=ipcbus_view_blob(ipcbus_view_get(candidate,"message"),&message_len);
		if(text&&message_len==15&&!memcmp(text,"ipcbus-kmsg-row",15))found_kmsg=true;
	}
	check(found_kmsg,"/dev/kmsg records appear unchanged through the object read path");
	log_state follow_start;
	log_state_get(&follow_start);
	uint64_t follow_after=follow_start.next_sequence-1;
	file*one=log_follow_file_new(follow_after,true,0);
	file*two=log_follow_file_new(follow_after,true,0);
	uint64_t follow_sequence;
	r=log_write_record(0,LOG_INFO,"ipcbus-follow-row",17,0,0,&follow_sequence);
	char stream_one[512],stream_two[512];
	size_t got_one=0,got_two=0;
	if(!r&&one)r=file_read(one,stream_one,sizeof(stream_one)-1,&got_one);
	if(!r&&two)r=file_read(two,stream_two,sizeof(stream_two)-1,&got_two);
	stream_one[got_one]=0;
	stream_two[got_two]=0;
	check(!r&&strstr(stream_one,"ipcbus-follow-row")&&
		strstr(stream_two,"ipcbus-follow-row")&&got_one==got_two,
		"two private Follow sessions replay the same record independently");
	if(one){
		task*self=task_current();
		uid_t saved=self->euid;
		uint64_t saved_caps = self->cap_effective;
		self->euid=4321;
		self->cap_effective = 0;
		size_t denied=0;
		check(file_read(one,stream_one,sizeof(stream_one),&denied)==EACCES,
			"a Follow session rechecks its caller after credentials change");
		self->euid=saved;
		self->cap_effective = saved_caps;
	}
	if(one)file_unref(one);
	if(two)file_unref(two);
	bool throttled=false;
	for(unsigned i=0;i<400;i++){
		uint64_t ignored;
		int wr=log_write_record(0,LOG_VERBOSE,"ipcbus-rate-row",15,9999,9999,&ignored);
		if(wr==EAGAIN)throttled=true;
	}
	check(throttled,"log Write has a bounded burst rate per authenticated caller");
	log_state before_wrap,after_wrap;
	log_state_get(&before_wrap);
	log_test_fill_records(400,640);
	log_state_get(&after_wrap);
	uint64_t cursor=0;
	int stale_cursor=log_cursor_after_sequence(after_wrap.oldest_sequence-2,true,&cursor);
	check(after_wrap.oldest_sequence>before_wrap.oldest_sequence&&
		after_wrap.dropped_records>0&&
		stale_cursor==EOVERFLOW,
		"ring eviction advances the oldest sequence and reports cursor loss");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"after");ipcbus_write_int(&w,after_wrap.oldest_sequence-2);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=identity_method("/kernel/log","Read",data,len,&reply_len);
	ipcbus_writer_fini(&w);
	page=ipcbus_view_root(reply,reply_len,NULL);
	check(r==EOVERFLOW&&ipcbus_view_int(ipcbus_view_get(page,"oldest"),&value)&&
		(uint64_t)value>=after_wrap.oldest_sequence&&
		ipcbus_view_get(page,"next").at,
		"an expired Read cursor fails with retained-range metadata");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"through");ipcbus_write_int(&w,after_wrap.oldest_sequence);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=identity_method("/kernel/log","Clear",data,len,&reply_len);
	ipcbus_writer_fini(&w);
	check(r==EOPNOTSUPP,"Clear does not invent destructive semantics absent from the log ABI");
}

static int sysfs_bytes(const char*path,void*buffer,size_t capacity,size_t*length){
	file*fo=NULL;
	size_t total=0;
	int r=file_open(NULL,&fo,path,FILE_READ);
	while(!r&&total<capacity){
		size_t got=0;
		if((r=file_read(fo,(uint8_t*)buffer+total,capacity-total,&got)))break;
		if(!got)break;
		total+=got;
	}
	if(fo)file_unref(fo);
	*length=total;
	return r;
}

static ipcbus_view acpi_row(ipcbus_view rows,const char*signature,int64_t instance){
	for(size_t i=0;i<ipcbus_view_count(rows);i++){
		ipcbus_view row=ipcbus_view_at(rows,i);
		const char*value=ipcbus_view_string(ipcbus_view_get(row,"signature"),NULL);
		int64_t current;
		if(value&&!strcmp(value,signature)&&
		   ipcbus_view_int(ipcbus_view_get(row,"instance"),&current)&&current==instance)return row;
	}
	return (ipcbus_view){0};
}

static int recv_changed_name(ipcbus_kconn*conn,const char*want,int timeout_ms){
	struct ipcbus_recv_ent ent;
	size_t got;
	int r=EAGAIN;
	for(unsigned i=0;i<16;i++){
		if((r=ipcbus_kconn_recv(conn,NULL,0,&ent,1,timeout_ms,&got)))break;
		if(!got)return EAGAIN;
		if(ent.type==IPCBUS_MSG_EVENT){
			const char*name=ipcbus_view_string(ipcbus_kconn_value(conn,&ent),NULL);
			r=name&&!strcmp(name,want)?0:EAGAIN;
		}else r=EAGAIN;
		if(ent.off!=IPCBUS_OFF_NONE)
			(void)ipcbus_kconn_recv(conn,&ent.handle,1,NULL,0,0,&got);
		if(!r)break;
	}
	return r;
}

static acpi_snapshot*acpi_object_fixture(void){
	uint8_t fadt[sizeof(acpi_fadt_links)-sizeof(acpi_header)]={0};
	uint8_t dsdt[8]={0x10,0x20,0x30,0x40};
	uint8_t facs[64]={0};
	uint8_t ssdt_first[8]={1,2,3,4,5,6,7,8};
	uint8_t ssdt_second[16]={9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24};
	acpi_table_identity identity;
	acpi_set_default_identity(&identity);
	memcpy(identity.oem_id,"AUXTST",sizeof(identity.oem_id));
	memcpy(identity.oem_table_id,"AUXTBL01",sizeof(identity.oem_table_id));
	acpi_set_builder*builder=acpi_set_create(&identity);
	if(!builder)return NULL;
	acpi_table_token facp=0,dsdt_table=0,facs_table=0,first=0,second=0;
	memcpy(facs,"FACS",4);
	uint32_t facs_length=sizeof(facs);
	memcpy(facs+4,&facs_length,sizeof(facs_length));
	int r=acpi_set_add_table(builder,"FACP",6,fadt,sizeof(fadt),&facp);
	if(!r)r=acpi_set_add_table(builder,"DSDT",2,dsdt,sizeof(dsdt),&dsdt_table);
	if(!r)r=acpi_set_add_facs(builder,facs,sizeof(facs),&facs_table);
	if(!r)r=acpi_set_add_table(builder,"SSDT",2,ssdt_first,sizeof(ssdt_first),&first);
	if(!r)r=acpi_set_add_table(builder,"SSDT",2,ssdt_second,sizeof(ssdt_second),&second);
	if(!r)r=acpi_set_link(builder,facp,ACPI_TABLE_LINK_DSDT,dsdt_table);
	if(!r)r=acpi_set_link(builder,facp,ACPI_TABLE_LINK_FACS,facs_table);
	acpi_snapshot*snapshot=r?NULL:acpi_set_finish(builder);
	acpi_set_destroy(builder);
	return snapshot;
}

static void acpi_object_tests(void){
	static const char path[]="/kernel/firmware/acpi";
	acpi_snapshot*original=NULL,*fixture=NULL;
	ipcbus_view summary,rows,row;
	file*fo=NULL,*snapshot_file=NULL;
	shmem_kmapping*map=NULL;
	void*address=NULL;
	unsigned seals=0;
	size_t length=0,rlen=0;
	int64_t generation=0,count=0,bytes=0,wanted=0;
	uint64_t original_generation=0,fixture_generation=0;
	uint8_t digest[CRYPTO_SHA256_DIGEST_SIZE]={0};
	const uint8_t*row_hash;
	bool digest_valid=false;
	ipcbus_writer w;
	const void*data;
	int r=firmware_tables_init();
	check(!r,"initialize ACPI providers before testing their object");
	original=acpi_snapshot_get(&original_generation);
	check(original!=NULL,"retain the boot ACPI set for object replacement tests");
	if(!original)return;
	acpi_table_provenance source=acpi_snapshot_provenance(original);
	check(source==ACPI_TABLE_GENERATED||source==ACPI_TABLE_INCOMING,
		"the boot ACPI set identifies its shared registry origin");
	check(file_open(NULL,&fo,"/firmware/acpi/generated",FILE_READ)==ENOENT,
		"remove the private generated-table sysfs file");
	if(fo)file_unref(fo),fo=NULL;
	fixture=acpi_object_fixture();
	check(fixture!=NULL,"build a generated ACPI set with duplicate signatures");
	if(!fixture)goto restore;
	check(acpi_snapshot_provenance(fixture)==ACPI_TABLE_GENERATED&&
		acpi_snapshot_table_count(fixture)==6,
		"the fixture inventories XSDT, FADT, duplicate SSDTs, DSDT and FACS");
	check(!acpi_snapshot_publish(fixture),
		"publish the fixture through the same table registry");
	acpi_snapshot*current=acpi_snapshot_get(&fixture_generation);
	acpi_snapshot_unref(current);
	check(!object_property(path,"Tables",&summary)&&
		ipcbus_view_int(ipcbus_view_get(summary,"generation"),&generation)&&
		ipcbus_view_int(ipcbus_view_get(summary,"count"),&count)&&
		ipcbus_view_int(ipcbus_view_get(summary,"bytes"),&bytes)&&
		generation==(int64_t)fixture_generation&&fixture_generation>original_generation&&
		count==6&&bytes>0,
		"ACPI Tables summarizes the current generation and bounded row bytes");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"property");ipcbus_write_string(&w,"Tables");
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=identity_method(path,"Snapshot",data,length,&rlen);
	ipcbus_writer_fini(&w);
	rows=ipcbus_view_root(reply,rlen,NULL);
	check(!r&&ipcbus_view_type(rows)==IPCBUS_TYPE_ARRAY&&ipcbus_view_count(rows)==6,
		"ACPI Snapshot returns one row for every table instance");
	row=acpi_row(rows,"SSDT",1);
	if(check(row.at!=NULL,"find the first duplicate SSDT instance")){
		check(ipcbus_view_int(ipcbus_view_get(row,"length_bytes"),&wanted)&&
			wanted==(int64_t)(sizeof(acpi_header)+sizeof(uint8_t[8]))&&
			view_is_string(ipcbus_view_get(row,"oem_id"),"AUXTST")&&
			view_is_string(ipcbus_view_get(row,"oem_table_id"),"AUXTBL01")&&
			view_is_string(ipcbus_view_get(row,"source"),"generated"),
			"the first SSDT row preserves identity, length and table origin");
		row_hash=ipcbus_view_blob(ipcbus_view_get(row,"sha256"),&length);
		check(row_hash&&length==sizeof(digest),"the SSDT row carries a SHA-256 digest");
		if(row_hash&&length==sizeof(digest)){
			memcpy(digest,row_hash,sizeof(digest));
			digest_valid=true;
		}
	}
	row=acpi_row(rows,"SSDT",2);
	if(check(row.at!=NULL,"find the second duplicate SSDT instance")){
		check(ipcbus_view_int(ipcbus_view_get(row,"length_bytes"),&wanted)&&
			wanted==(int64_t)(sizeof(acpi_header)+sizeof(uint8_t[16])),
			"the second SSDT instance is identified independently by length");
	}
	row=acpi_row(rows,"FACS",1);
	check(row.at!=NULL&&view_is_string(ipcbus_view_get(row,"oem_id"),"")&&
		view_is_string(ipcbus_view_get(row,"oem_table_id"),""),
		"FACS is selectable without inventing ACPI header identifiers");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"property");ipcbus_write_string(&w,"Tables");
	ipcbus_write_key(&w,"generation");ipcbus_write_int(&w,generation-1);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=identity_method(path,"Snapshot",data,length,&rlen);
	ipcbus_writer_fini(&w);
	check(r==EAGAIN,"ACPI Snapshot rejects a stale table-set generation");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"property");ipcbus_write_string(&w,"Missing");
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=identity_method(path,"Snapshot",data,length,&rlen);
	ipcbus_writer_fini(&w);
	check(r==ENOENT,"ACPI Snapshot rejects an absent bulk property");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"signature");ipcbus_write_string(&w,"SSDT");
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,1);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=identity_method(path,"ReadTable",data,length,&rlen);
	ipcbus_writer_fini(&w);
	if(!r){
		int32_t fds[1]={-1};
		ipcbus_fdset fdset={.fds=fds,.count=1};
		ipcbus_view reply_view=ipcbus_view_root(reply,rlen,&fdset);
		ipcbus_shm_ref shm={0};
		int64_t schema=0,table_generation=0,reply_instance=0;
		const void*reply_hash;
		check(ipcbus_view_int(ipcbus_view_get(reply_view,"schema_version"),&schema)&&schema==1&&
			ipcbus_view_int(ipcbus_view_get(reply_view,"generation"),&table_generation)&&
			table_generation==generation&&
			view_is_string(ipcbus_view_get(reply_view,"signature"),"SSDT")&&
			ipcbus_view_int(ipcbus_view_get(reply_view,"instance"),&reply_instance)&&reply_instance==1&&
			ipcbus_view_int(ipcbus_view_get(reply_view,"length_bytes"),&wanted)&&
			wanted==(int64_t)(sizeof(acpi_header)+8)&&
			ipcbus_view_shm(ipcbus_view_get(reply_view,"value"),&shm)&&!shm.writable&&
			!shm.offset&&shm.size==(uint64_t)wanted,
			"ReadTable returns the selected sealed raw table bytes");
		reply_hash=ipcbus_view_blob(ipcbus_view_get(reply_view,"sha256"),&length);
		check(digest_valid&&reply_hash&&length==sizeof(digest)&&
			!memcmp(reply_hash,digest,sizeof(digest)),
			"ReadTable and the inventory hash the same table bytes");
	}
	{
		unsigned mode=0;
		check(!list_mode(path, "ReadTable", IPCBUS_OBJ_METHOD, &mode) && mode == 0510,
		      "raw ACPI table reads remain restricted to the ACPI group");
		check(!list_mode(path, "Snapshot", IPCBUS_OBJ_METHOD, &mode) && mode == 0550,
		      "ACPI table inventory snapshots remain restricted to the ACPI group");
		check(!list_mode(path,"Tables",IPCBUS_OBJ_PROPERTY,&mode)&&mode==0444,
			"ACPI table inventory metadata is public");
	}
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"signature");ipcbus_write_string(&w,"SSDT");
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,1);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=identity_method_as(1234,path,"ReadTable",data,length,&rlen);
	ipcbus_writer_fini(&w);
	check(r==EACCES,"a non-root caller cannot read raw ACPI tables");
	check(!object_property(path,"Capabilities",&summary)&&
		view_has_string(ipcbus_view_get(summary,"properties"),"Tables")&&
		view_has_string(ipcbus_view_get(summary,"methods"),"ReadTable")&&
		view_has_string(ipcbus_view_get(summary,"channels"),"Changed"),
		"ACPI capabilities expose the implemented properties, methods and channel");
	const acpi_node*second=acpi_snapshot_table_find(fixture,"SSDT",2);
	check(second!=NULL,"select a duplicate table directly from the registry");
	if(second&&!acpi_snapshot_table_file(fixture,second,&length,&snapshot_file)){
		check(length==second->length&&!shmem_get_seals(snapshot_file,&seals)&&
			(seals&(SHMEM_SEAL_SHRINK|SHMEM_SEAL_GROW|SHMEM_SEAL_SEAL))==
			(SHMEM_SEAL_SHRINK|SHMEM_SEAL_GROW|SHMEM_SEAL_SEAL),
			"the raw table snapshot is sealed against resize");
		if(!shmem_kmap(snapshot_file,0,length,false,&map,&address)){
			check(!memcmp(address,acpi_node_bytes(fixture,second),length),
				"the sealed snapshot contains the selected duplicate table");
		}
	}
	if(map)shmem_kunmap(map),map=NULL;
	if(snapshot_file)file_unref(snapshot_file),snapshot_file=NULL;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"signature");ipcbus_write_string(&w,"NOPE");
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,1);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=identity_method(path,"ReadTable",data,length,&rlen);
	ipcbus_writer_fini(&w);
	check(r==ENOENT,"ReadTable reports an absent signature");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"signature");ipcbus_write_string(&w,"SSDT");
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,3);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=identity_method(path,"ReadTable",data,length,&rlen);
	ipcbus_writer_fini(&w);
	check(r==ENOENT,"ReadTable reports an absent duplicate instance");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"signature");ipcbus_write_string(&w,"SSDT");
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,0);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=identity_method(path,"ReadTable",data,length,&rlen);
	ipcbus_writer_fini(&w);
	check(r==EINVAL,"ReadTable requires a positive table instance");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"signature");ipcbus_write_string(&w,"SSDT");
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,1);
	ipcbus_write_key(&w,"extra");ipcbus_write_int(&w,1);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=identity_method(path,"ReadTable",data,length,&rlen);
	ipcbus_writer_fini(&w);
	check(r==EINVAL,"ReadTable rejects unknown request members");
restore:
	if(fixture){
		ipcbus_kconn*conn=NULL;
		ipcbus_ksub*sub=NULL;
		bool observing=!ipcbus_kconn_create(0,&conn)&&
			!ipcbus_kconn_subscribe(conn,path,"Changed",0,&sub);
		uint64_t current_generation=0;
		int restored=acpi_snapshot_publish(original);
		acpi_snapshot*current=acpi_snapshot_get(&current_generation);
		check(!restored&&current==original&&current_generation>fixture_generation,
			"restore the boot ACPI table set with a newer generation");
		acpi_snapshot_unref(current);
		if(observing)check(!recv_changed_name(conn,"Tables",-1),
			"ACPI replacement notifies Changed subscribers");
		if(sub)ipcbus_ksub_destroy(sub);
		if(conn)ipcbus_kconn_destroy(conn);
		acpi_snapshot_unref(fixture);
	}
	acpi_snapshot_unref(original);
}

static void firmware_fdt_object_tests(void){
	static const char path[]="/kernel/firmware/fdt";
	ipcbus_view info,summary;
	firmware_table*table=NULL;
	crypto_hash*hash=NULL;
	int64_t size_bytes=0,version=0,generation=0,count=0,bytes=0;
	uint8_t digest[CRYPTO_SHA256_DIGEST_SIZE]={0};
	const void*value;
	size_t length=0,rlen=0;
	ipcbus_writer w;
	const void*data;
	int r;
	if(!fdt_address){
		check(!firmware_table_get(FIRMWARE_TABLE_FDT),"leave the FDT object absent without a device tree");
		return;
	}
	r=firmware_tables_init();
	table=firmware_table_get(FIRMWARE_TABLE_FDT);
	check(!r&&table,"retain the boot device tree for the firmware object");
	if(!table)return;
	if(check(!object_property(path,"Info",&info),"read the FDT Info property")&&
	   ipcbus_view_int(ipcbus_view_get(info,"size_bytes"),&size_bytes)&&
	   ipcbus_view_int(ipcbus_view_get(info,"version"),&version)){
		value=ipcbus_view_blob(ipcbus_view_get(info,"sha256"),&length);
		check(size_bytes==(int64_t)firmware_table_size(table)&&
			version==(int64_t)fdt_version(firmware_table_data(table))&&
			view_is_string(ipcbus_view_get(info,"source"),"boot")&&
			value&&length==sizeof(digest),
			"FDT Info reports the retained size, format version and source");
		if(value)memcpy(digest,value,sizeof(digest));
		else memzero(digest,sizeof(digest));
	}
	hash=crypto_hash_create(CRYPTO_ALGORITHM_SHA256);
	if(check(hash!=NULL,"create an FDT digest context")){
		uint8_t expected[CRYPTO_SHA256_DIGEST_SIZE];
		r=crypto_hash_update(hash,firmware_table_data(table),firmware_table_size(table));
		if(!r)r=crypto_hash_final(hash,expected,sizeof(expected));
		check(!r&&!memcmp(expected,digest,sizeof(digest)),"FDT Info hashes exactly the retained bytes");
	}
	check(!object_property(path,"Blob",&summary)&&
		ipcbus_view_int(ipcbus_view_get(summary,"generation"),&generation)&&
		ipcbus_view_int(ipcbus_view_get(summary,"count"),&count)&&
		ipcbus_view_int(ipcbus_view_get(summary,"bytes"),&bytes)&&
		view_is_string(ipcbus_view_get(summary,"encoding"),"bytes")&&
		generation==1&&count==1&&bytes==(int64_t)firmware_table_size(table),
		"FDT Blob is a bounded byte-summary with a stable generation");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"property");ipcbus_write_string(&w,"Blob");
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=identity_method(path,"Snapshot",data,length,&rlen);
	ipcbus_writer_fini(&w);
	if(!r){
		int32_t fds[1]={-1};
		ipcbus_fdset fdset={.fds=fds,.count=1};
		ipcbus_view reply_view=ipcbus_view_root(reply,rlen,&fdset);
		ipcbus_shm_ref shm={0};
		int64_t schema=0,instance=0,sample_ns=0;
		check(ipcbus_view_int(ipcbus_view_get(reply_view,"schema_version"),&schema)&&schema==1&&
			ipcbus_view_int(ipcbus_view_get(reply_view,"instance"),&instance)&&instance==1&&
			ipcbus_view_int(ipcbus_view_get(reply_view,"generation"),&generation)&&generation==1&&
			ipcbus_view_int(ipcbus_view_get(reply_view,"sample_ns"),&sample_ns)&&sample_ns>=0&&
			view_is_string(ipcbus_view_get(reply_view,"encoding"),"bytes")&&
			ipcbus_view_shm(ipcbus_view_get(reply_view,"value"),&shm)&&!shm.writable&&
			!shm.offset&&shm.size==firmware_table_size(table),
			"FDT Snapshot describes a read-only sealed Blob window");
	}
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"property");ipcbus_write_string(&w,"Blob");
	ipcbus_write_key(&w,"generation");ipcbus_write_int(&w,2);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=identity_method(path,"Snapshot",data,length,&rlen);
	ipcbus_writer_fini(&w);
	check(r==EAGAIN,"FDT Snapshot rejects a stale generation");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"property");ipcbus_write_string(&w,"Info");
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=identity_method(path,"Snapshot",data,length,&rlen);
	ipcbus_writer_fini(&w);
	check(r==EOPNOTSUPP,"FDT Snapshot refuses a non-bulk property");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=identity_method(path,"Snapshot",data,length,&rlen);
	ipcbus_writer_fini(&w);
	check(r==EINVAL,"FDT Snapshot requires its bulk property name");
	check(identity_method(path,"Snapshot",NULL,0,&rlen)==EINVAL,
		"FDT Snapshot requires a property request");
	{
		size_t capacity=firmware_table_size(table)+1;
		uint8_t*bytes_out=malloc(capacity);
		if(check(bytes_out!=NULL,"allocate the sysfs FDT comparison buffer")){
			check(!sysfs_bytes("/sys/firmware/fdt",bytes_out,capacity,&length)&&
				length==firmware_table_size(table)&&
				!memcmp(bytes_out,firmware_table_data(table),length),
				"sysfs firmware FDT reads the identical retained bytes");
			free(bytes_out);
		}
	}
	crypto_hash_free(hash);
	firmware_table_unref(table);
}

static void smbios_object_tests(void){
	static const char path[]="/kernel/firmware/smbios";
	ipcbus_view info,table,show;
	firmware_table*original;
	firmware_table*fdt;
	int64_t generation=0,count=0,bytes=0,size=0;
	size_t length=0,reply_length=0;
	ipcbus_writer w;
	const void*data;
	int r;
	r=firmware_tables_init();
	original=firmware_table_get(FIRMWARE_TABLE_SMBIOS3);
	fdt=firmware_table_get(FIRMWARE_TABLE_FDT);
	check(!r,"initialize the firmware table registry");
	check(original!=NULL,"retain the boot SMBIOS table");
	check(fdt!=NULL,"retain the boot FDT for an SMBIOS input");
	if(!original||!fdt){
		firmware_table_unref(original);
		firmware_table_unref(fdt);
		return;
	}
	if(check(!object_property(path,"Info",&info),"read the SMBIOS Info property")&&
	   ipcbus_view_int(ipcbus_view_get(info,"size_bytes"),&size)&&
	   ipcbus_view_int(ipcbus_view_get(info,"generation"),&generation)){
		check(size==(int64_t)firmware_table_size(original)&&generation>0&&
			ipcbus_view_string(ipcbus_view_get(info,"source"),NULL),
			"SMBIOS Info reports retained size, source and generation");
	}
	check(!object_property(path,"Table",&table)&&
		ipcbus_view_int(ipcbus_view_get(table,"generation"),&generation)&&
		ipcbus_view_int(ipcbus_view_get(table,"count"),&count)&&
		ipcbus_view_int(ipcbus_view_get(table,"bytes"),&bytes)&&
		view_is_string(ipcbus_view_get(table,"encoding"),"bytes")&&
		count>0&&bytes==(int64_t)firmware_table_size(original),
		"SMBIOS Table summarizes the retained structure table");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&length);
	check(identity_method(path,"Show",data,length,&reply_length)==EACCES,
		"root without a system role cannot read raw SMBIOS records");
	if(!r)r=admin_method(path,"Show",data,length,&reply_length);
	ipcbus_writer_fini(&w);
	check(!r,"a system administrator can read raw SMBIOS records");
	if(!r){
		show=ipcbus_view_root(reply,reply_length,NULL);
		ipcbus_view blob=ipcbus_view_get(show,"table");
		const void*value=ipcbus_view_blob(blob,&length);
		int64_t shown_size=0;
		check(ipcbus_view_int(ipcbus_view_get(show,"size"),&shown_size)&&
			shown_size==(int64_t)firmware_table_size(original)&&
			ipcbus_view_string(ipcbus_view_get(show,"source"),NULL)&&
			value&&length>0,"SMBIOS Show retains its source, size and payload shape");
	}
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"property");ipcbus_write_string(&w,"Table");
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=admin_method(path,"Snapshot",data,length,&reply_length);
	ipcbus_writer_fini(&w);
	if(!r){
		int32_t fds[1]={-1};
		ipcbus_fdset fdset={.fds=fds,.count=1};
		ipcbus_view value=ipcbus_view_root(reply,reply_length,&fdset);
		ipcbus_shm_ref shm={0};
		int64_t schema=0;
		check(ipcbus_view_int(ipcbus_view_get(value,"schema_version"),&schema)&&schema==1&&
			ipcbus_view_int(ipcbus_view_get(value,"length_bytes"),&size)&&
			size==(int64_t)firmware_table_size(original)&&
			ipcbus_view_shm(ipcbus_view_get(value,"value"),&shm)&&!shm.writable&&
			shm.size==firmware_table_size(original),
			"SMBIOS Snapshot returns a read-only sealed table window");
	}
	check(admin_method(path,"Snapshot",NULL,0,&reply_length)==EINVAL,
		"SMBIOS Snapshot requires a request map");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"property");ipcbus_write_string(&w,"Table");
	ipcbus_write_key(&w,"generation");
	ipcbus_write_int(&w,INT64_MAX);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=admin_method(path,"Snapshot",data,length,&reply_length);
	ipcbus_writer_fini(&w);
	check(r==EAGAIN,"SMBIOS Snapshot rejects a stale generation");
	unsigned mode=0;
	check(!list_mode(path, "Load", IPCBUS_OBJ_METHOD, &mode) && mode == 0700 &&
		!list_mode(path, "LoadSnapshot", IPCBUS_OBJ_METHOD, &mode) && mode == 0700 &&
		!list_mode(path,"Snapshot",IPCBUS_OBJ_METHOD,&mode)&&mode==0500,
		"SMBIOS loading and bulk reads retain private lookup modes");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"path");ipcbus_write_string(&w,"/missing");
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=identity_method_as(1234,path,"Load",data,length,&reply_length);
	ipcbus_writer_fini(&w);
	check(r==EACCES,"a non-root caller cannot load an SMBIOS description by path");
	file*input=NULL;
	shmem_kmapping*map=NULL;
	void*address;
	void*dt=malloc(16384);
	size_t input_size=0;
	if(dt){
		fdt32_t version[]={cpu_to_fdt32(3),cpu_to_fdt32(8),0};
		int parent,target;
		if(!fdt_create_empty_tree(dt,16384)&&
		   !fdt_setprop_string(dt,0,"compatible","auxiliaryos,smbios-machine")&&
		   (parent=fdt_add_subnode(dt,0,"smbios"))>=0&&
		   !fdt_setprop(dt,parent,"version",version,sizeof(version))&&
		   (target=fdt_add_subnode(dt,parent,"table@1"))>=0&&
		   !fdt_setprop_u32(dt,target,"type",1)&&
		   !fdt_setprop_string(dt,target,"manufacturer","AuxiliaryOS test")&&
		   !fdt_setprop_string(dt,target,"product-name","External SMBIOS fixture")&&
		   !fdt_setprop_u32(dt,target,"wake-up-type",2))input_size=fdt_totalsize(dt);
	}
	uint64_t before=firmware_table_generation();
	if(input_size&&!shmem_file_create("smbios-input",input_size,FILE_READ|FILE_WRITE,&input)&&
	   !shmem_kmap(input,0,input_size,true,&map,&address)){
		memcpy(address,dt,input_size);
		shmem_kunmap(map),map=NULL;
		ipcbus_kconn*conn=NULL;
		ipcbus_ksub*sub=NULL;
		bool observing=!ipcbus_kconn_create(0,&conn)&&
			!ipcbus_kconn_subscribe(conn,path,"Changed",0,&sub);
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"file");ipcbus_write_fd(&w,0);
		ipcbus_write_map_end(&w);
		r=ipcbus_writer_finish(&w,&data,&length);
		if(!r)r=identity_method_files_as(0,path,"LoadSnapshot",data,length,&input,1,
			&reply_length);
		if(!r)check(identity_method_files_as(1234,path,"LoadSnapshot",data,length,&input,1,
			&reply_length)==EACCES,
			"a non-root caller cannot load a passed SMBIOS description");
		ipcbus_writer_fini(&w);
		check(!r&&firmware_table_generation()>before,
			"LoadSnapshot loads a device-tree description through a passed descriptor");
		if(!r)check(!object_property(path,"Info",&info)&&
			view_is_string(ipcbus_view_get(info,"source"),"file descriptor"),
			"FD-backed loading publishes its replacement source");
		if(observing)check(!recv_changed_name(conn,"Table",-1),
			"SMBIOS replacement notifies Changed subscribers");
		if(sub)ipcbus_ksub_destroy(sub);
		if(conn)ipcbus_kconn_destroy(conn);
	}else check(false,"create an FD-backed SMBIOS description input");
	if(map)shmem_kunmap(map);
	if(input)file_unref(input);
	free(dt);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=identity_method(path,"Clear",data,length,&reply_length);
	ipcbus_writer_fini(&w);
	check(!r,"Clear restores the baseline or embedded SMBIOS description");
	firmware_table_unref(fdt);
	firmware_table_unref(original);
}

#if defined(__aarch64__)
static int sysfs_text(const char*path,char*out,size_t capacity){
	size_t length=0;
	int r;
	for(unsigned tries=0;tries<100;tries++){
		length=0;
		r=sysfs_bytes(path,out,capacity-1,&length);
		if(r!=ENXIO)break;
		task_msleep(1);
	}
	if(!r)out[length]=0;
	return r;
}
#endif

static void kexec_object_tests(void){
#if defined(__aarch64__)
	static const char path[]="/kernel/kexec";
	ipcbus_view loaded,crash,image,capabilities;
	bool value=false,segments=false,crash_capability=true;
	int64_t generation=0;
	char text[16];
	check(!object_property(path,"Capabilities",&capabilities)&&
		ipcbus_view_bool(ipcbus_view_get(capabilities,"segments"),&segments)&&segments&&
		ipcbus_view_bool(ipcbus_view_get(capabilities,"file_load"),&segments)&&segments&&
		ipcbus_view_bool(ipcbus_view_get(capabilities,"crash"),&crash_capability)&&!crash_capability,
		"kexec capabilities describe loading without a crash-image path");
	ipcbus_kconn*conn=NULL;
	ipcbus_ksub*sub=NULL;
	kexec_linux_test_clear();
	bool observing=!ipcbus_kconn_create(0,&conn)&&
		!ipcbus_kconn_subscribe(conn,path,"Changed",0,&sub);
	check(!object_property(path,"Loaded",&loaded)&&ipcbus_view_bool(loaded,&value)&&!value&&
		!object_property(path,"CrashLoaded",&crash)&&ipcbus_view_bool(crash,&value)&&!value,
		"kexec publishes cleared normal and crash flags");
	check(!sysfs_text("/sys/kernel/kexec_loaded",text,sizeof(text))&&!strcmp(text,"0\n")&&
		!sysfs_text("/sys/kernel/kexec_crash_loaded",text,sizeof(text))&&!strcmp(text,"0\n"),
		"kexec sysfs flags share the cleared object state");
	check(!object_property(path,"Image",&image)&&
		ipcbus_view_int(ipcbus_view_get(image,"generation"),&generation)&&
		ipcbus_view_is_null(ipcbus_view_get(image,"arch"))&&
		ipcbus_view_is_null(ipcbus_view_get(image,"entry")),
		"an unloaded kexec image has no architecture or entry");
	kexec_linux_test_install(7,KEXEC_ARCH_AARCH64,UINT64_C(0x40080000));
	if(observing)check(!recv_changed_name(conn,"Loaded",-1),
		"kexec image installation notifies Changed subscribers");
	check(!object_property(path,"Loaded",&loaded)&&ipcbus_view_bool(loaded,&value)&&value&&
		!sysfs_text("/sys/kernel/kexec_loaded",text,sizeof(text))&&!strcmp(text,"1\n"),
		"Loaded and kexec_loaded agree after an image is installed");
	if(check(!object_property(path,"Image",&image),"read the installed kexec image")){
		size_t length=0;
		const void*entry=ipcbus_view_blob(ipcbus_view_get(image,"entry"),&length);
		uint64_t address=0;
		if(entry&&length==sizeof(address))memcpy(&address,entry,length);
		check(ipcbus_view_int(ipcbus_view_get(image,"generation"),&generation)&&generation==7&&
			view_is_string(ipcbus_view_get(image,"arch"),"arm64")&&
			address==UINT64_C(0x40080000),
			"Image reports the installed generation, architecture and entry");
	}
	ipcbus_kread read={.uid=1234};
	ipcbus_writer w;
	const void*data;
	size_t length=0,reply_length=0;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"path");ipcbus_write_string(&w,path);
	ipcbus_write_map_end(&w);
	int r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=identity_method_ctx_as(1234,AUX_ROLE_NONE,"/bus","Properties",data,length,
		NULL,0,&read,&reply_length);
	if(!r){
		ipcbus_view properties=ipcbus_view_root(reply,reply_length,NULL);
		ipcbus_view restricted=ipcbus_view_get(properties,"Image");
		check(ipcbus_view_type(restricted)==IPCBUS_TYPE_MAP&&
			ipcbus_view_is_null(ipcbus_view_get(restricted,"entry")),
			"a non-root caller sees the kexec image identity without its entry");
	}
	read.uid = 0;
	read.ptrace.valid = true;
	r = identity_method_ctx_as(0, AUX_ROLE_NONE, "/bus", "Properties", data, length, NULL,
				   0, &read, &reply_length);
	check(!r && ipcbus_view_is_null(ipcbus_view_get(
			    ipcbus_view_get(
				    ipcbus_view_root(reply, reply_length, NULL),
				    "Image"),
			    "entry")),
	      "root without CAP_SYS_ADMIN cannot see the kexec entry address");
	read.uid = 1234;
	read.ptrace.effective = 1ULL << NS_CAP_SYS_ADMIN;
	r = identity_method_ctx_as(1234, AUX_ROLE_NONE, "/bus", "Properties", data, length,
				   NULL, 0, &read, &reply_length);
	check(!r && ipcbus_view_type(ipcbus_view_get(
			    ipcbus_view_get(
				    ipcbus_view_root(reply, reply_length, NULL),
				    "Image"),
			    "entry")) == IPCBUS_TYPE_BLOB,
	      "non-root CAP_SYS_ADMIN can see the kexec entry address");
	ipcbus_writer_fini(&w);
	kexec_linux_test_clear();
	check(!object_property(path,"Loaded",&loaded)&&ipcbus_view_bool(loaded,&value)&&!value&&
		!sysfs_text("/sys/kernel/kexec_loaded",text,sizeof(text))&&!strcmp(text,"0\n"),
		"clearing a kexec image updates the object and sysfs view");
	if(observing)check(!recv_changed_name(conn,"Loaded",-1),
		"kexec image removal notifies Changed subscribers");
	if(sub)ipcbus_ksub_destroy(sub);
	if(conn)ipcbus_kconn_destroy(conn);
#endif
}

static int ipcbus_device_selftest(void){
	passed=failed=0;
	device_identity_tests();
	event_object_tests();
	block_object_tests();
	system_proc_formatter_tests();
	system_app_reclaim_listener_tests();
	system_object_tests();
	boot_object_tests();
	mount_object_tests();
	mount_namespace_view_tests();
	task_object_tests();
	log_object_tests();
	firmware_fdt_object_tests();
	log_info("IPCBUS device identity self test done: %u passed, %u failed",passed,failed);
	return failed?-1:0;
}

REGISTER_DRIVER_SELFTEST(ipcbus_device,"ipcbus-device","IPCBUS generic device identity",ipcbus_device_selftest,SELFTEST_DEFAULT);

static int ipcbus_acpi_selftest(void){
	passed=failed=0;
	acpi_object_tests();
	log_info("IPCBUS ACPI table object self test done: %u passed, %u failed",passed,failed);
	return failed?-1:0;
}

REGISTER_DRIVER_SELFTEST(ipcbus_acpi,"ipcbus-acpi","IPCBUS ACPI table object",ipcbus_acpi_selftest,SELFTEST_DEFAULT);

static int ipcbus_smbios_selftest(void){
	passed=failed=0;
	smbios_object_tests();
	log_info("IPCBUS SMBIOS object self test done: %u passed, %u failed",passed,failed);
	return failed?-1:0;
}

REGISTER_DRIVER_SELFTEST(ipcbus_smbios,"ipcbus-smbios","IPCBUS SMBIOS object",ipcbus_smbios_selftest,SELFTEST_DEFAULT);

static int ipcbus_kexec_selftest(void){
	passed=failed=0;
	kexec_object_tests();
	log_info("IPCBUS kexec object self test done: %u passed, %u failed",passed,failed);
	return failed?-1:0;
}

REGISTER_DRIVER_SELFTEST(ipcbus_kexec,"ipcbus-kexec","IPCBUS kexec image state",ipcbus_kexec_selftest,SELFTEST_DEFAULT);

struct gpio_object_fixture{
	bool value[4];
	bool output[4];
	unsigned config;
};

static int gpio_object_direction(gpio_chip*chip,unsigned offset){
	struct gpio_object_fixture*fixture=gpiochip_get_data(chip);
	return fixture->output[offset]?GPIO_DIRECTION_OUTPUT:GPIO_DIRECTION_INPUT;
}

static int gpio_object_input(gpio_chip*chip,unsigned offset){
	struct gpio_object_fixture*fixture=gpiochip_get_data(chip);
	fixture->output[offset]=false;
	return 0;
}

static int gpio_object_output(gpio_chip*chip,unsigned offset,bool value){
	struct gpio_object_fixture*fixture=gpiochip_get_data(chip);
	fixture->output[offset]=true;
	fixture->value[offset]=value;
	return 0;
}

static int gpio_object_get(gpio_chip*chip,unsigned offset){
	struct gpio_object_fixture*fixture=gpiochip_get_data(chip);
	return fixture->value[offset]?1:0;
}

static int gpio_object_set(gpio_chip*chip,unsigned offset,bool value){
	struct gpio_object_fixture*fixture=gpiochip_get_data(chip);
	fixture->value[offset]=value;
	return 0;
}

static int gpio_object_config(gpio_chip*chip,unsigned offset,unsigned flags){
	struct gpio_object_fixture*fixture=gpiochip_get_data(chip);
	(void)offset;
	fixture->config=flags;
	return 0;
}

static const gpio_ops gpio_object_ops={
	.get_direction=gpio_object_direction,
	.direction_input=gpio_object_input,
	.direction_output=gpio_object_output,
	.get=gpio_object_get,
	.set=gpio_object_set,
	.set_config=gpio_object_config,
};

static int gpio_object_request(ipcbus_kconn*conn,const char*path,
	uint32_t instance,const uint32_t*offsets,unsigned count,
	const char*direction,const bool*values,bool active_low,
	const char*edge,uint32_t debounce,const char*consumer,
	char*out,size_t out_cap,uint32_t*out_instance){
	ipcbus_writer w;
	const void*data;
	size_t len,path_len;
	int status=0,r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,instance);
	ipcbus_write_key(&w,"offsets");ipcbus_write_array_begin(&w);
	for(unsigned i=0;i<count;i++)ipcbus_write_int(&w,offsets[i]);
	ipcbus_write_array_end(&w);
	ipcbus_write_key(&w,"direction");ipcbus_write_string(&w,direction);
	if(values&&!strcmp(direction,"out")){
		ipcbus_write_key(&w,"values");ipcbus_write_array_begin(&w);
		for(unsigned i=0;i<count;i++)ipcbus_write_bool(&w,values[i]);
		ipcbus_write_array_end(&w);
	}
	ipcbus_write_key(&w,"active_low");ipcbus_write_bool(&w,active_low);
	if(edge){
		ipcbus_write_key(&w,"edge");ipcbus_write_string(&w,edge);
	}
	if(debounce){
		ipcbus_write_key(&w,"debounce_us");
		ipcbus_write_int(&w,debounce);
	}
	ipcbus_write_key(&w,"consumer");ipcbus_write_string(&w,consumer);
	ipcbus_write_map_end(&w);
	if((r=w.error||ipcbus_writer_finish(&w,&data,&len)))goto out;
	r=selftest_wait_call(conn,path,"Request",data,len,reply,sizeof(reply),
		&reply_len,&status,0);
	if(r)goto out;
	if(status<0){r=-status;goto out;}
	{
		ipcbus_view value=ipcbus_view_root(reply,reply_len,NULL);
		const char*session_path=ipcbus_view_string(
			ipcbus_view_get(value,"path"),&path_len);
		int64_t session_instance;
		if(!session_path||path_len>=out_cap||
		   !ipcbus_view_int(ipcbus_view_get(value,"instance"),
		   &session_instance)||session_instance<1||
		   session_instance>INT32_MAX){
			r=EBADMSG;
			goto out;
		}
		memcpy(out,session_path,path_len);
		out[path_len]=0;
		*out_instance=(uint32_t)session_instance;
	}
out:
	ipcbus_writer_fini(&w);
	return r;
}

static int gpio_object_method(ipcbus_kconn*conn,const char*path,
	const char*name,const void*request,size_t request_len){
	int status=0,r=selftest_wait_call(conn,path,name,request,request_len,
		reply,sizeof(reply),&reply_len,&status,0);
	return r?:status<0?-status:0;
}

static bool gpio_object_bool_array(const char*path,const char*name,
	const bool*wanted,unsigned count){
	ipcbus_view value;
	if(object_property(path,name,&value)||
	   ipcbus_view_type(value)!=IPCBUS_TYPE_ARRAY||
	   ipcbus_view_count(value)!=count)return false;
	for(unsigned i=0;i<count;i++){
		bool got;
		if(!ipcbus_view_bool(ipcbus_view_at(value,i),&got)||got!=wanted[i])
			return false;
	}
	return true;
}

static bool gpio_object_wait_gone(const char*path){
	char buf[64];
	size_t len;
	selftest_wait_loop_state("OwnerBus property disappears","path=%s missing=0",path){
		if(ipcbus_kproperty_get(path,"OwnerBus",buf,sizeof(buf),&len,NULL)==ENOENT)
			return true;
		task_msleep(10);
	}
}

static int gpio_object_wait_release(gpio_chip*chip,unsigned offset){
	gpio_desc*desc;
	int r=EBUSY;
	selftest_wait_loop_state("GPIO descriptor can be requested again","offset=%u result=%d",offset,r){
		if(!(desc=gpio_to_desc(chip,offset,GPIO_ACTIVE_HIGH)))return errno?:ENODEV;
		r=gpiod_request(desc,"gpio-release-test");
		gpiod_put(desc);
		if(!r)return 0;
		task_msleep(10);
	}
}

static int gpio_object_recv_event(ipcbus_kconn*conn,int64_t*offset,
	char*edge,size_t edge_size,int64_t*sequence){
	struct ipcbus_recv_ent ent;
	size_t got;
	for(unsigned i=0;i<100;i++){
		int r=selftest_wait_recv(conn,NULL,0,&ent,1,&got);
		if(r||!got)continue;
		if(ent.type==IPCBUS_MSG_EVENT){
			ipcbus_view value=ipcbus_kconn_value(conn,&ent);
			const char*name=ipcbus_view_string(
				ipcbus_view_get(value,"edge"),NULL);
			int ok=ipcbus_view_int(ipcbus_view_get(value,"offset"),
				offset)&&ipcbus_view_int(
				ipcbus_view_get(value,"sequence"),sequence)&&name;
			if(ok)strlcpy(edge,name,edge_size);
			if(ent.off!=IPCBUS_OFF_NONE)
				(void)ipcbus_kconn_recv(conn,&ent.handle,1,NULL,0,
					0,&got);
			if(ok)return 0;
		}else if(ent.off!=IPCBUS_OFF_NONE)
			(void)ipcbus_kconn_recv(conn,&ent.handle,1,NULL,0,0,&got);
	}
	return ETIMEDOUT;
}

static int gpio_object_set_values(ipcbus_kconn*conn,const char*path,
	uint32_t instance,const bool*mask,const bool*values,unsigned count){
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,instance);
	ipcbus_write_key(&w,"mask");ipcbus_write_array_begin(&w);
	for(unsigned i=0;i<count;i++)ipcbus_write_bool(&w,mask[i]);
	ipcbus_write_array_end(&w);
	ipcbus_write_key(&w,"values");ipcbus_write_array_begin(&w);
	for(unsigned i=0;i<count;i++)ipcbus_write_bool(&w,values[i]);
	ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	if(!(r=w.error))r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=gpio_object_method(conn,path,"SetValues",data,len);
	ipcbus_writer_fini(&w);
	return r;
}

static int gpio_object_reconfigure(ipcbus_kconn*conn,const char*path,
	uint32_t instance,const char*direction,const char*edge,
	uint32_t debounce){
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,instance);
	ipcbus_write_key(&w,"configuration");ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"direction");ipcbus_write_string(&w,direction);
	if(edge){
		ipcbus_write_key(&w,"edge");ipcbus_write_string(&w,edge);
	}
	if(debounce){
		ipcbus_write_key(&w,"debounce_us");
		ipcbus_write_int(&w,debounce);
	}
	ipcbus_write_map_end(&w);
	ipcbus_write_map_end(&w);
	if(!(r=w.error))r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=gpio_object_method(conn,path,"Reconfigure",data,len);
	ipcbus_writer_fini(&w);
	return r;
}

static int gpio_object_reconfigure_bad_active_low(
	struct ipcbus_conn *conn, const char *path, uint32_t instance)
{
	ipcbus_writer w;
	const void *data;
	size_t len;
	int r;

	ipcbus_writer_init(&w, NULL, 0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w, "instance");
	ipcbus_write_int(&w, instance);
	ipcbus_write_key(&w, "configuration");
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w, "direction");
	ipcbus_write_string(&w, "in");
	ipcbus_write_key(&w, "active_low");
	ipcbus_write_string(&w, "invalid");
	ipcbus_write_map_end(&w);
	ipcbus_write_map_end(&w);
	r = w.error;
	if (!r)
		r = ipcbus_writer_finish(&w, &data, &len);
	if (!r)
		r = gpio_object_method(conn, path, "Reconfigure", data, len);
	ipcbus_writer_fini(&w);
	return r;
}

static int gpio_object_write_bad_active_low(const char *path, int32_t *status)
{
	ipcbus_writer w;
	const void *data;
	size_t len;
	int r;

	ipcbus_writer_init(&w, NULL, 0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w, "direction");
	ipcbus_write_string(&w, "in");
	ipcbus_write_key(&w, "active_low");
	ipcbus_write_string(&w, "invalid");
	ipcbus_write_map_end(&w);
	r = w.error;
	if (!r)
		r = ipcbus_writer_finish(&w, &data, &len);
	if (!r)
		r = ipcbus_kproperty_write(path, "Configuration", data, len,
			1000, status);
	ipcbus_writer_fini(&w);
	return r;
}

static bool gpio_object_configuration_is_default(const char *path)
{
	ipcbus_view value;
	const char *direction, *edge;
	int64_t debounce;
	bool active_low;

	if (object_property(path, "Configuration", &value))
		return false;
	direction = ipcbus_view_string(ipcbus_view_get(value, "direction"),
		NULL);
	edge = ipcbus_view_string(ipcbus_view_get(value, "edge"), NULL);
	if (!direction || !edge)
		return false;
	return !strcmp(direction, "in") && !strcmp(edge, "falling") &&
		ipcbus_view_int(ipcbus_view_get(value, "debounce_us"),
			&debounce) && debounce == 50 &&
		ipcbus_view_bool(ipcbus_view_get(value, "active_low"),
			&active_low) && !active_low;
}

static int gpio_object_close(ipcbus_kconn*conn,const char*path,
	uint32_t instance){
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,instance);
	ipcbus_write_map_end(&w);
	if(!(r=w.error))r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=gpio_object_method(conn,path,"Close",data,len);
	ipcbus_writer_fini(&w);
	return r;
}

static unsigned gpio_object_names_up(ipcbus_kconn*conn){
	struct ipcbus_recv_ent ent;
	unsigned count=0;
	size_t got;
	while(!ipcbus_kconn_recv(conn,NULL,0,&ent,1,0,&got)&&got){
		if(ent.type==IPCBUS_MSG_UP)count++;
		if(ent.off!=IPCBUS_OFF_NONE)
			(void)ipcbus_kconn_recv(conn,&ent.handle,1,NULL,0,0,&got);
	}
	return count;
}

// how many objects conn is shown under prefix by /bus List or ListPage
static int gpio_object_listed(ipcbus_kconn*conn,const char*method,const char*prefix){
	static uint64_t listed[2048];
	ipcbus_writer w;
	const void*data;
	size_t len,got=0;
	int status=0,r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"prefix");ipcbus_write_string(&w,prefix);
	ipcbus_write_map_end(&w);
	if(!(r=w.error))r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=selftest_wait_call(conn,"/bus",method,data,len,listed,sizeof(listed),&got,&status,0);
	ipcbus_writer_fini(&w);
	if(r||status<0)return -1;
	ipcbus_view rows=ipcbus_view_root(listed,got,NULL);
	if(!strcmp(method,"ListPage"))rows=ipcbus_view_get(rows,"entries");
	return (int)ipcbus_view_count(rows);
}

static void gpio_object_tests(void){
	struct gpio_object_fixture fixture;
	gpio_chip chip;
	device*dev;
	ipcbus_kconn*conn=NULL,*other=NULL,*watcher=NULL;
	ipcbus_ksub*sub=NULL,*own_names=NULL,*other_names=NULL;
	ipcbus_view value;
	gpio_desc*desc;
	char path[256],session[256],second[256],third[256];
	char edge_name[16];
	uint32_t session_instance=0,second_instance=0,third_instance=0;
	int64_t count_before=0,count_after=0,number=0,sequence=0,offset=0;
	uint32_t instance=0;
	bool chip_added=false;
	int r;
	memzero(&fixture,sizeof(fixture));
	memzero(&chip,sizeof(chip));
	dev=object_device("gpio:objects",drv_system);
	if(!check(dev!=NULL,"register a GPIO object device"))goto out;
	if(!check(!driver_call_probe(dev),"start the GPIO object device"))goto out;
	device_bus_flush();
	instance=dev->bus_instance;
	check(!kobject_bus_path(path,sizeof(path),"/kernel/gpio",dev->id),
		"build the GPIO object path");
	check(!property_int("/kernel/gpio","Count",&count_before),
		"read the GPIO root count before publication");
	chip=(gpio_chip){
		.label=dev->id,
		.dev=dev,
		.ops=&gpio_object_ops,
		.driver_data=&fixture,
		.ngpio=4,
		.base=-1,
	};
	if(!check(!gpiochip_add(&chip),"register a synthetic GPIO chip"))goto out;
	chip_added=true;
	device_bus_flush();
	check(instance&&!property_int("/kernel/gpio","Count",&number)&&
		number==count_before+1,
		"publishing a GPIO chip updates the root inventory");
	check(!object_property(path,"Info",&value)&&
		ipcbus_view_int(ipcbus_view_get(value,"line_count"),&number)&&
		number==4,
		"GPIO Info reports the line count");
	check(!object_property(path,"Lines",&value)&&
		ipcbus_view_int(ipcbus_view_get(value,"count"),&number)&&
		number==4,
		"GPIO Lines summary reports the same count");
	check(!object_property(path,"Capabilities",&value)&&
		view_has_string(ipcbus_view_get(value,"methods"),"Request")&&
		view_has_string(ipcbus_view_get(value,"methods"),"Snapshot"),
		"GPIO Capabilities lists Request and Snapshot");
	if(!check(!ipcbus_kconn_create(0,&conn)&&
		!ipcbus_kconn_create(0,&other),
		"create GPIO test buses"))goto out;
	{
		ipcbus_writer w;
		const void*data;
		size_t len,reply_size;
		ipcbus_view root,shm_value;
		ipcbus_shm_ref shm={0};
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,instance);
		ipcbus_write_key(&w,"property");
		ipcbus_write_string(&w,"Lines");
		ipcbus_write_map_end(&w);
		r=w.error||ipcbus_writer_finish(&w,&data,&len);
		if(!r)r=gpio_object_method(conn,path,"Snapshot",data,len);
		ipcbus_writer_fini(&w);
		int32_t fds[1]={-1};
		ipcbus_fdset fdset={.fds=fds,.count=1};
		root=ipcbus_view_root(reply,reply_len,&fdset);
		shm_value=ipcbus_view_get(root,"value");
		reply_size=reply_len;
		check(!r&&ipcbus_view_int(ipcbus_view_get(root,"generation"),
			&number)&&number>=1&&
			!strcmp(ipcbus_view_string(ipcbus_view_get(root,
			"encoding"),NULL),"ipcbus-value")&&
			ipcbus_view_shm(shm_value,&shm)&&!shm.writable&&
			shm.size>0&&reply_size>0,
			"GPIO Snapshot returns a sealed Lines snapshot");
	}
	{
		ipcbus_writer w;
		const void*data;
		size_t len;
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"instance");
		ipcbus_write_int(&w,instance+1);
		ipcbus_write_key(&w,"property");
		ipcbus_write_string(&w,"Lines");
		ipcbus_write_map_end(&w);
		r=w.error||ipcbus_writer_finish(&w,&data,&len);
		if(!r)r=gpio_object_method(conn,path,"Snapshot",data,len);
		ipcbus_writer_fini(&w);
		check(r==ESTALE,"GPIO Snapshot rejects a stale chip instance");
	}
	{
		uint32_t offsets[]={1,1};
		check(gpio_object_request(conn,path,instance,offsets,2,"in",NULL,
			false,"rising",0,"dup",session,sizeof(session),
			&session_instance)==EINVAL,
			"GPIO Request rejects an offset named twice in one list");
	}
	{
		uint32_t offsets[]={4};
		check(gpio_object_request(conn,path,instance,offsets,1,"in",NULL,
			false,"rising",0,"range",session,sizeof(session),
			&session_instance)==EINVAL,
			"GPIO Request rejects an out-of-range offset");
	}
	{
		uint32_t offsets[]={1};
		check(gpio_object_request(conn,path,instance+1,offsets,1,"in",
			NULL,false,"rising",0,"instance",session,
			sizeof(session),&session_instance)==ESTALE,
			"GPIO Request rejects a stale chip instance");
	}
	{
		ipcbus_writer w;
		const void*data;
		size_t len;
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"offsets");ipcbus_write_array_begin(&w);
		ipcbus_write_int(&w,1);
		ipcbus_write_array_end(&w);
		ipcbus_write_key(&w,"direction");ipcbus_write_string(&w,"in");
		ipcbus_write_key(&w,"consumer");ipcbus_write_string(&w,"missing");
		ipcbus_write_map_end(&w);
		r=w.error||ipcbus_writer_finish(&w,&data,&len);
		if(!r)r=gpio_object_method(conn,path,"Request",data,len);
		ipcbus_writer_fini(&w);
		check(r==EINVAL,"GPIO Request requires its chip instance");
	}
	desc=gpio_to_desc(&chip,3,GPIO_ACTIVE_HIGH);
	check(desc&&!gpiod_request(desc,"gpio-hog-object"),
		"claim one line as a firmware-style hog");
	{
		uint32_t offsets[]={1,3};
		check(gpio_object_request(conn,path,instance,offsets,2,"in",NULL,
			false,"rising",0,"group",session,sizeof(session),
			&session_instance)==EBUSY,
			"GPIO Request rejects a group containing a claimed line");
	}
	if(desc)gpiod_put(desc);
	desc=NULL;
	check(!ipcbus_kconn_create(0,&watcher)&&
		!ipcbus_kconn_subscribe_ex(watcher,"/kernel/gpio",NULL,
			IPCBUS_REG_NAMES,0,&other_names)&&
		!ipcbus_kconn_subscribe_ex(conn,"/kernel/gpio",NULL,
			IPCBUS_REG_NAMES,0,&own_names),
		"watch the names under the GPIO root");
	if(watcher)(void)gpio_object_names_up(watcher);
	(void)gpio_object_names_up(conn);
	{
		uint32_t offsets[]={1};
		check(!gpio_object_request(conn,path,instance,offsets,1,"in",NULL,
			false,"rising",0,"bus-input",session,sizeof(session),
			&session_instance),
			"a failed group leaves the other lines free for a new group");
	}
	check(gpio_object_names_up(conn)==9,
		"the session owner is told of its nine objects");
	check(watcher&&!gpio_object_names_up(watcher),
		"another bus never learns a GPIO session path");
	if(own_names)ipcbus_ksub_destroy(own_names),own_names=NULL;
	check(gpio_object_listed(conn,"List",session)==9&&
		gpio_object_listed(conn,"ListPage",session)==9,
		"the session owner lists its nine objects");
	check(watcher&&!gpio_object_listed(watcher,"List",session),
		"another bus cannot List a session");
	check(watcher&&!gpio_object_listed(watcher,"ListPage",session),
		"another bus cannot ListPage a session");
	{
		ipcbus_ksub*mine=NULL,*theirs=NULL;
		check(watcher&&!ipcbus_kconn_subscribe_ex(conn,session,"Close",IPCBUS_REG_METHOD,0,&mine)&&
			!ipcbus_kconn_subscribe_ex(watcher,session,"Close",IPCBUS_REG_METHOD,0,&theirs)&&
			gpio_object_names_up(conn)==1&&!gpio_object_names_up(watcher),
			"watching a session method by name tells only its owner");
		if(mine)ipcbus_ksub_destroy(mine);
		if(theirs)ipcbus_ksub_destroy(theirs);
	}
	check(!ipcbus_kconn_subscribe(conn,session,"Events",1,&sub),
		"subscribe to a GPIO session's private events");
	drain(conn);
	fixture.value[1]=true;
	check(!gpio_object_recv_event(conn,&offset,edge_name,
		sizeof(edge_name),&sequence)&&offset==1&&!strcmp(edge_name,
		"rising")&&sequence>0,
		"GPIO Events reports an edge with offset and sequence");
	{
		bool wanted[]={true};
		check(gpio_object_bool_array(session,"Values",wanted,1),
			"GPIO Values resamples the physical input");
	}
	{
		bool mask[]={true},values[]={true};
		check(gpio_object_set_values(conn,session,session_instance+1,
			mask,values,1)==ESTALE,
			"GPIO SetValues rejects a stale session instance");
		check(gpio_object_set_values(conn,session,session_instance,
			mask,values,1)==EPERM,
			"GPIO SetValues refuses an input line");
	}
	if(sub)ipcbus_ksub_destroy(sub),sub=NULL;
	check(!gpio_object_close(conn,session,session_instance),
		"close a GPIO session");
	check(gpio_object_wait_gone(session),
		"a closed GPIO session removes its object path");
	check(!gpio_object_wait_release(&chip,1),
		"closing a GPIO session releases its line");
	{
		uint32_t offsets[]={0,1};
		bool values[]={true,false};
		check(!gpio_object_request(conn,path,instance,offsets,2,"out",
			values,true,NULL,0,"bus-output",second,sizeof(second),
			&second_instance),
			"request a polarised output group");
		check(fixture.output[0]&&fixture.output[1]&&
			!fixture.value[0]&&fixture.value[1],
			"active-low output writes the physical inverse");
	}
	{
		bool wanted[]={true,false};
		check(gpio_object_bool_array(second,"Values",wanted,2),
			"GPIO Values reports logical output levels");
	}
	{
		bool mask[]={true,true},values[]={false,true},wanted[]={false,true};
		check(!gpio_object_set_values(conn,second,second_instance,
			mask,values,2),
			"set both lines of an output group atomically");
		check(fixture.value[0]&&!fixture.value[1],
			"active-low SetValues drives the physical levels");
		check(gpio_object_bool_array(second,"Values",wanted,2),
			"SetValues updates the logical Values view");
	}
	check(!gpio_object_reconfigure(conn,second,second_instance,"out",NULL,0),
		"reconfigure an output group");
	check(!object_property(second,"Configuration",&value)&&
		!strcmp(ipcbus_view_string(ipcbus_view_get(value,"direction"),
		NULL),"out")&&
		ipcbus_view_bool(ipcbus_view_get(value,"active_low"),&(bool){false}),
		"Configuration reports the committed output map");
	{
		ipcbus_writer w;
		const void*data;
		size_t len;
		int32_t status=0;
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"direction");ipcbus_write_string(&w,"in");
		ipcbus_write_key(&w,"edge");ipcbus_write_string(&w,"falling");
		ipcbus_write_key(&w,"debounce_us");ipcbus_write_int(&w,50);
		ipcbus_write_map_end(&w);
		r=w.error||ipcbus_writer_finish(&w,&data,&len);
		if(!r)r=ipcbus_kproperty_write(second,"Configuration",data,len,
			1000,&status);
		ipcbus_writer_fini(&w);
		check(!r&&status>=0&&!object_property(second,"Configuration",
			&value)&&
			!strcmp(ipcbus_view_string(ipcbus_view_get(value,
			"direction"),NULL),"in")&&
			!strcmp(ipcbus_view_string(ipcbus_view_get(value,
			"edge"),NULL),"falling")&&
			ipcbus_view_int(ipcbus_view_get(value,"debounce_us"),
			&number)&&number==50,
			"a reviewed Configuration write reaches hardware and state");
	}
	{
		unsigned int before = fixture.config;

		check(gpio_object_reconfigure_bad_active_low(conn, second,
			second_instance) == EINVAL &&
			fixture.config == before &&
			gpio_object_configuration_is_default(second),
			"Reconfigure rejects a malformed active_low without changing state");
	}
	{
		unsigned int before = fixture.config;
		int32_t status = 0;

		check(gpio_object_write_bad_active_low(second, &status) == EINVAL &&
			status == -EINVAL && fixture.config == before &&
			gpio_object_configuration_is_default(second),
			"Configuration rejects a malformed active_low without changing state");
	}
	{
		bool mask[]={true,false},values[]={true,false};
		check(gpio_object_set_values(conn,second,second_instance+1,
			mask,values,2)==ESTALE,
			"GPIO SetValues validates the instance before hardware");
		check(gpio_object_reconfigure(conn,second,second_instance+1,
			"out",NULL,0)==ESTALE,
			"GPIO Reconfigure validates the instance before hardware");
		check(gpio_object_close(conn,second,second_instance+1)==ESTALE,
			"GPIO Close rejects a stale instance");
	}
	{
		perm_cred mine={.uid=0,.bus=((ipcbus_conn*)conn)->id,.caps=NS_CAP_FULL};
		perm_cred theirs={.uid=0,.bus=((ipcbus_conn*)other)->id,.caps=NS_CAP_FULL};
		security_subject_capture(task_current(),&mine.security);
		security_subject_capture(task_current(),&theirs.security);
		check(!ipcbus_property_lookup(second,"Values",&mine,PERM_READ,
			NULL,NULL)&&
			ipcbus_property_lookup(second,"Values",&theirs,PERM_READ,
			NULL,NULL)==EACCES,
			"another bus cannot read a session's Values");
	}
	ipcbus_kconn_destroy(conn);
	conn=NULL;
	check(gpio_object_wait_gone(second),
		"bus death removes its GPIO session path");
	check(!gpio_object_wait_release(&chip,0)&&
		!gpio_object_wait_release(&chip,1),
		"bus death releases every line of the session");
	{
		uint32_t offsets[]={2};
		bool values[]={true};
		check(!gpio_object_request(other,path,instance,offsets,1,"out",
			values,false,NULL,0,"remove",third,sizeof(third),
			&third_instance),
			"request a line before removing its controller");
	}
	check(!gpiochip_remove(&chip),
		"removing a controller destroys its active bus session");
	chip_added=false;
	check(gpio_object_wait_gone(third),
		"controller removal removes the active session path");
	check(!property_int("/kernel/gpio","Count",&count_after)&&
		count_after==count_before,
		"removing a controller restores the root count");
	check(ipcbus_kproperty_get(path,"Info",reply,sizeof(reply),&reply_len,
		NULL)==ENOENT,
		"controller removal removes the GPIO leaf");
out:
	if(sub)ipcbus_ksub_destroy(sub);
	if(own_names)ipcbus_ksub_destroy(own_names);
	if(other_names)ipcbus_ksub_destroy(other_names);
	if(watcher)ipcbus_kconn_destroy(watcher);
	if(conn)ipcbus_kconn_destroy(conn);
	if(other)ipcbus_kconn_destroy(other);
	if(chip_added)(void)gpiochip_remove(&chip);
	object_device_free(dev);
	device_bus_flush();
}

static int ipcbus_gpio_objects_selftest(void){
	passed=failed=0;
	gpio_object_tests();
	log_info("IPCBUS GPIO object self test done: %u passed, %u failed",
		passed,failed);
	return failed?-1:0;
}

REGISTER_DRIVER_SELFTEST(ipcbus_gpio_objects,"ipcbus-gpio",
	"IPCBUS GPIO controller and session objects",
	ipcbus_gpio_objects_selftest,SELFTEST_DEFAULT);


static i2c_adapter i2c_object_adapter={.name="i2c-object-test",.nr=-1};
static uint8_t i2c_object_write[32];
static size_t i2c_object_write_len;
static unsigned i2c_object_calls;
static unsigned i2c_object_eagain;
static bool i2c_object_partial;
static bool i2c_object_short;

static int i2c_object_xfer(i2c_adapter*adapter,i2c_msg*msgs,int count,int*done){
	(void)adapter;
	i2c_object_calls++;
	if(i2c_object_eagain){
		i2c_object_eagain--;
		return EAGAIN;
	}
	if(i2c_object_partial&&count>1){
		*done=1;
		return 0;
	}
	for(int i=0;i<count;i++){
		if(msgs[i].flags&I2C_M_RECV_LEN){
			/* A controller puts the count and up to a full block behind what was asked. */
			if(mm_slab_size(msgs[i].buf)<(size_t)msgs[i].len+I2C_SMBUS_BLOCK_MAX){
				i2c_object_short=true;
				continue;
			}
			msgs[i].buf[0]=I2C_SMBUS_BLOCK_MAX;
			for(unsigned j=1;j<=I2C_SMBUS_BLOCK_MAX;j++)msgs[i].buf[j]=(uint8_t)j;
			msgs[i].len+=I2C_SMBUS_BLOCK_MAX;
		}else if(msgs[i].flags&I2C_M_RD){
			for(unsigned j=0;j<msgs[i].len;j++)
				msgs[i].buf[j]=(uint8_t)(0x20+msgs[i].addr+j);
		}else{
			i2c_object_write_len=MIN((size_t)msgs[i].len,
				sizeof(i2c_object_write));
			memcpy(i2c_object_write,msgs[i].buf,i2c_object_write_len);
		}
	}
	*done=count;
	return 0;
}

static uint32_t i2c_object_functionality(i2c_adapter*adapter){
	(void)adapter;
	return I2C_FUNC_I2C|I2C_FUNC_10BIT_ADDR|I2C_FUNC_SMBUS_BYTE|
		I2C_FUNC_SMBUS_BYTE_DATA|I2C_FUNC_SMBUS_WORD_DATA|I2C_FUNC_SMBUS_READ_BLOCK_DATA;
}

static const i2c_algorithm i2c_object_algo={
	.master_xfer=i2c_object_xfer,
	.functionality=i2c_object_functionality,
};

static int i2c_object_call(const char*path,const char*name,
	const void*request,size_t request_len,size_t*out_len){
	int32_t status=0;
	int r=selftest_wait_call(NULL,path,name,request,request_len,reply,
		sizeof(reply),out_len,&status,0);
	return r?:status<0?-status:0;
}

static void i2c_object_tests(void){
	const char*path="/kernel/i2c/i2c-object-test";
	ipcbus_view info,view,value;
	ipcbus_writer w;
	const void*data;
	size_t len;
	int64_t number,instance=0;
	int r;
	ipcbus_kconn*conn=NULL;
	i2c_client*client=NULL;
	check(!i2c_add_adapter(&i2c_object_adapter),"register a synthetic I2C adapter");
	if(!object_property(path,"Info",&info)){
		check(!strcmp(ipcbus_view_string(ipcbus_view_get(info,"name"),
			NULL),"i2c-object-test"),"I2C Info reports the adapter name");
		check(ipcbus_view_int(ipcbus_view_get(info,"max_messages"),&number)&&
			number==I2C_RDWR_IOCTL_MAX_MSGS,
			"I2C Info reports the message limit");
	}else check(false,"read synthetic I2C Info");
	check(!object_property(path,"Instance",&view)&&
		ipcbus_view_int(view,&instance)&&instance>0,
		"I2C Instance identifies this provider lifetime");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,instance);
	ipcbus_write_key(&w,"messages");ipcbus_write_array_begin(&w);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"address");ipcbus_write_int(&w,0x50);
	ipcbus_write_key(&w,"data");ipcbus_write_blob(&w,"ab",2);
	ipcbus_write_map_end(&w);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"address");ipcbus_write_int(&w,0x51);
	ipcbus_write_key(&w,"read");ipcbus_write_bool(&w,true);
	ipcbus_write_key(&w,"length");ipcbus_write_int(&w,3);
	ipcbus_write_map_end(&w);
	ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	r=w.error||ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=i2c_object_call(path,"Transfer",data,len,&reply_len);
	ipcbus_writer_fini(&w);
	check(!r,"I2C Transfer performs a combined write/read transaction");
	view=ipcbus_view_root(reply,reply_len,NULL);
	check(ipcbus_view_int(ipcbus_view_get(view,"completed_messages"),
		&number)&&number==2,"I2C Transfer reports completed messages");
	check(ipcbus_view_type(ipcbus_view_get(view,"reads"))==IPCBUS_TYPE_ARRAY&&
		ipcbus_view_count(ipcbus_view_get(view,"reads"))==1,
		"I2C Transfer returns one blob per read message");
	value=ipcbus_view_at(ipcbus_view_get(view,"reads"),0);
	check(ipcbus_view_type(value)==IPCBUS_TYPE_BLOB&&
		ipcbus_view_blob(value,&len)&&len==3&&
		((const uint8_t*)ipcbus_view_blob(value,NULL))[0]==0x71,
		"I2C Transfer preserves read bytes and order");
	check(i2c_object_write_len==2&&i2c_object_write[0]=='a'&&
		i2c_object_write[1]=='b',
		"I2C Transfer passes write bytes to the adapter");
	static const struct{int64_t flags;int status;const char*what;}flag_cases[]={
		{I2C_M_RECV_LEN,0,"I2C Transfer keeps room for the block of a length-prefixed read"},
		{I2C_M_DMA_SAFE,EINVAL,"I2C Transfer refuses a claim about the kernel's buffer"},
	};
	for(size_t i=0;i<ARRAY_SIZE(flag_cases);i++){
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,instance);
		ipcbus_write_key(&w,"messages");ipcbus_write_array_begin(&w);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"address");ipcbus_write_int(&w,0x51);
		ipcbus_write_key(&w,"read");ipcbus_write_bool(&w,true);
		ipcbus_write_key(&w,"flags");ipcbus_write_int(&w,flag_cases[i].flags);
		ipcbus_write_key(&w,"length");ipcbus_write_int(&w,1);
		ipcbus_write_map_end(&w);
		ipcbus_write_array_end(&w);
		ipcbus_write_map_end(&w);
		r=w.error||ipcbus_writer_finish(&w,&data,&len);
		if(!r)r=i2c_object_call(path,"Transfer",data,len,&reply_len);
		ipcbus_writer_fini(&w);
		if(!i){
			view=ipcbus_view_root(reply,reply_len,NULL);
			value=ipcbus_view_at(ipcbus_view_get(view,"reads"),0);
			check(!r&&!i2c_object_short&&ipcbus_view_blob(value,&len)&&len==1U+I2C_SMBUS_BLOCK_MAX&&
				((const uint8_t*)ipcbus_view_blob(value,NULL))[I2C_SMBUS_BLOCK_MAX]==I2C_SMBUS_BLOCK_MAX,
				flag_cases[i].what);
		}else check(r==flag_cases[i].status,flag_cases[i].what);
	}
	unsigned calls=i2c_object_calls;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,instance+1);
	ipcbus_write_key(&w,"messages");ipcbus_write_array_begin(&w);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"address");ipcbus_write_int(&w,0x50);
	ipcbus_write_key(&w,"data");ipcbus_write_blob(&w,"x",1);
	ipcbus_write_map_end(&w);
	ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	r=w.error||ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=i2c_object_call(path,"Transfer",data,len,&reply_len);
	ipcbus_writer_fini(&w);
	check(r==ESTALE&&i2c_object_calls==calls,
		"I2C Transfer rejects a stale adapter instance before hardware");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,instance+1);
	ipcbus_write_key(&w,"address");ipcbus_write_int(&w,0x50);
	ipcbus_write_key(&w,"read");ipcbus_write_bool(&w,true);
	ipcbus_write_key(&w,"command");ipcbus_write_int(&w,0x10);
	ipcbus_write_key(&w,"protocol");ipcbus_write_string(&w,"byte-data");
	ipcbus_write_map_end(&w);
	r=w.error||ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=i2c_object_call(path,"Smbus",data,len,&reply_len);
	ipcbus_writer_fini(&w);
	check(r==ESTALE&&i2c_object_calls==calls,
		"I2C Smbus rejects a stale adapter instance before hardware");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,instance);
	ipcbus_write_key(&w,"address");ipcbus_write_int(&w,0x50);
	ipcbus_write_key(&w,"read");ipcbus_write_bool(&w,true);
	ipcbus_write_key(&w,"command");ipcbus_write_int(&w,0x10);
	ipcbus_write_key(&w,"protocol");ipcbus_write_string(&w,"byte-data");
	ipcbus_write_map_end(&w);
	r=w.error||ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=i2c_object_call(path,"Smbus",data,len,&reply_len);
	ipcbus_writer_fini(&w);
	check(!r,"I2C Smbus performs a byte-data read");
	view=ipcbus_view_root(reply,reply_len,NULL);
	check(ipcbus_view_type(ipcbus_view_get(view,"data"))==IPCBUS_TYPE_BLOB,
		"I2C Smbus returns a data blob");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,instance);
	ipcbus_write_key(&w,"messages");ipcbus_write_array_begin(&w);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"address");ipcbus_write_int(&w,0x50);
	ipcbus_write_key(&w,"read");ipcbus_write_bool(&w,true);
	ipcbus_write_key(&w,"length");ipcbus_write_int(&w,1);
	ipcbus_write_map_end(&w);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"address");ipcbus_write_int(&w,0x51);
	ipcbus_write_key(&w,"read");ipcbus_write_bool(&w,true);
	ipcbus_write_key(&w,"length");ipcbus_write_int(&w,1);
	ipcbus_write_map_end(&w);
	ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	r=w.error||ipcbus_writer_finish(&w,&data,&len);
	i2c_object_partial=true;
	if(!r)r=i2c_object_call(path,"Transfer",data,len,&reply_len);
	i2c_object_partial=false;
	view=ipcbus_view_root(reply,reply_len,NULL);
	check(!r&&ipcbus_view_int(ipcbus_view_get(view,
		"completed_messages"),&number)&&number==1&&
		ipcbus_view_int(ipcbus_view_get(view,"error"),&number)&&
		number==EIO,
		"I2C Transfer reports partial completion with a nonzero error");
	ipcbus_writer_fini(&w);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,instance);
	ipcbus_write_key(&w,"retries");ipcbus_write_int(&w,2);
	ipcbus_write_key(&w,"messages");ipcbus_write_array_begin(&w);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"address");ipcbus_write_int(&w,0x50);
	ipcbus_write_key(&w,"read");ipcbus_write_bool(&w,true);
	ipcbus_write_key(&w,"length");ipcbus_write_int(&w,1);
	ipcbus_write_map_end(&w);
	ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	r=w.error||ipcbus_writer_finish(&w,&data,&len);
	i2c_object_eagain=2;
	if(!r)r=i2c_object_call(path,"Transfer",data,len,&reply_len);
	i2c_object_eagain=0;
	check(!r,"I2C Transfer retries an adapter EAGAIN");
	ipcbus_writer_fini(&w);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,instance);
	ipcbus_write_key(&w,"retries");ipcbus_write_int(&w,1);
	ipcbus_write_key(&w,"messages");ipcbus_write_array_begin(&w);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"address");ipcbus_write_int(&w,0x50);
	ipcbus_write_key(&w,"read");ipcbus_write_bool(&w,true);
	ipcbus_write_key(&w,"length");ipcbus_write_int(&w,1);
	ipcbus_write_map_end(&w);
	ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	r=w.error||ipcbus_writer_finish(&w,&data,&len);
	i2c_object_eagain=2;
	if(!r)r=i2c_object_call(path,"Transfer",data,len,&reply_len);
	i2c_object_eagain=0;
	check(r==EAGAIN,"I2C Transfer honors the retry bound");
	ipcbus_writer_fini(&w);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,instance);
	ipcbus_write_key(&w,"messages");ipcbus_write_array_begin(&w);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"address");ipcbus_write_int(&w,0x50);
	ipcbus_write_key(&w,"flags");ipcbus_write_int(&w,I2C_M_NO_RD_ACK);
	ipcbus_write_key(&w,"read");ipcbus_write_bool(&w,true);
	ipcbus_write_key(&w,"length");ipcbus_write_int(&w,1);
	ipcbus_write_map_end(&w);
	ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	r=w.error||ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=i2c_object_call(path,"Transfer",data,len,&reply_len);
	ipcbus_writer_fini(&w);
	check(r==EOPNOTSUPP,"I2C Transfer refuses an unsupported protocol flag");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,instance);
	ipcbus_write_key(&w,"messages");ipcbus_write_array_begin(&w);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"address");ipcbus_write_int(&w,0x2a0);
	ipcbus_write_key(&w,"ten_bit");ipcbus_write_bool(&w,true);
	ipcbus_write_key(&w,"read");ipcbus_write_bool(&w,true);
	ipcbus_write_key(&w,"length");ipcbus_write_int(&w,1);
	ipcbus_write_map_end(&w);
	ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	r=w.error||ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=i2c_object_call(path,"Transfer",data,len,&reply_len);
	ipcbus_writer_fini(&w);
	check(!r,"I2C Transfer accepts a 10-bit address when supported");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,instance);
	ipcbus_write_key(&w,"messages");ipcbus_write_array_begin(&w);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"address");ipcbus_write_int(&w,0x80);
	ipcbus_write_key(&w,"read");ipcbus_write_bool(&w,true);
	ipcbus_write_key(&w,"length");ipcbus_write_int(&w,1);
	ipcbus_write_map_end(&w);
	ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	r=w.error||ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=i2c_object_call(path,"Transfer",data,len,&reply_len);
	ipcbus_writer_fini(&w);
	check(r==ERANGE,"I2C Transfer rejects a 7-bit address above 0x7f");
	client=i2c_new_client_device(&i2c_object_adapter,"object-client",0x52);
	check(client!=NULL,"register an I2C client on the synthetic adapter");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,instance);
	ipcbus_write_key(&w,"messages");ipcbus_write_array_begin(&w);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"address");ipcbus_write_int(&w,0x52);
	ipcbus_write_key(&w,"read");ipcbus_write_bool(&w,true);
	ipcbus_write_key(&w,"length");ipcbus_write_int(&w,1);
	ipcbus_write_map_end(&w);
	ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	r=w.error||ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=i2c_object_call(path,"Transfer",data,len,&reply_len);
	ipcbus_writer_fini(&w);
	check(r==EBUSY,"I2C Transfer refuses a registered client address");
	(void)r;
	{
		ipcbus_view clients;
		check(!object_property(path,"Clients",&clients)&&
			ipcbus_view_int(ipcbus_view_get(clients,"count"),&number)&&
			number==1,
			"I2C Clients reports the registered client count");
	}
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"property");ipcbus_write_string(&w,"Clients");
	ipcbus_write_map_end(&w);
	r=w.error||ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=i2c_object_call(path,"Snapshot",data,len,&reply_len);
	ipcbus_writer_fini(&w);
	check(!r,"I2C Snapshot returns the client rows");
	view=ipcbus_view_root(reply,reply_len,NULL);
	check(ipcbus_view_type(ipcbus_view_get(view,"value"))==IPCBUS_TYPE_SHM,
		"I2C Snapshot carries a sealed shared value");
	{
		const char*property=ipcbus_view_string(
			ipcbus_view_get(view,"encoding"),NULL);
		check(property&&!strcmp(property,"ipcbus-value"),
			"I2C Snapshot declares its encoding");
	}
	if(client)i2c_unregister_client(client);
	{
		ipcbus_view clients;
		check(!object_property(path,"Clients",&clients)&&
			ipcbus_view_int(ipcbus_view_get(clients,"count"),&number)&&
			number==0,
			"I2C Clients count follows unregistration");
	}
	check(!i2c_del_adapter(&i2c_object_adapter),
		"remove the synthetic I2C adapter");
	check(ipcbus_kproperty_get(path,"Info",reply,sizeof(reply),&reply_len,
		NULL)==ENOENT,"removing an I2C adapter removes its object");
	(void)conn;(void)number;
}

static int ipcbus_i2c_objects_selftest(void){
	passed=failed=0;
	i2c_object_adapter.algo=&i2c_object_algo;
	i2c_object_tests();
	log_info("IPCBUS I2C object self test done: %u passed, %u failed",
		passed,failed);
	return failed?-1:0;
}

REGISTER_DRIVER_SELFTEST(ipcbus_i2c_objects,"ipcbus-i2c",
	"IPCBUS I2C adapter and transfer objects",
	ipcbus_i2c_objects_selftest,SELFTEST_DEFAULT);

#define LOOP_REQ_BACKING (1U<<0)
#define LOOP_REQ_OFFSET  (1U<<1)
#define LOOP_REQ_LIMIT   (1U<<2)
#define LOOP_REQ_BLOCK   (1U<<3)
#define LOOP_REQ_RO      (1U<<4)
#define LOOP_REQ_AC      (1U<<5)
#define LOOP_REQ_DIO     (1U<<6)
#define LOOP_REQ_PRIVATE (1U<<7)

static const char*const loop_object_root="/kernel/block/loop";

static void loop_test_stop_block_probe(const char*object_path){
	gendisk*disk;
	const char*name;
	if(!object_path||!(name=strrchr(object_path,'/'))||!name[1])return;
	disk=blk_disk_get_by_name(name+1);
	if(!disk)return;
	blk_disk_probe_stop(disk);
	blk_disk_put(disk);
}

static void loop_test_log_block_busy(const char*object_path,const char*operation){
	file*device=NULL;
	gendisk*disk;
	char path[64];
	const char*name;
	unsigned openers,in_flight,probe_users;
	int r;
	if(!object_path||!(name=strrchr(object_path,'/'))||!name[1])return;
	if(snprintf(path,sizeof(path),"/dev/%s",name+1)<0)return;
	if((r=file_open(NULL,&device,path,FILE_READ))){
		log_error("%s: loop state inspection failed: %d",operation,r);
		return;
	}
	disk=blk_file_disk(device);
	if(disk){
		spinlock_lock(&disk->lifetime_lock);
		openers=disk->openers;
		in_flight=disk->in_flight;
		probe_users=disk->probe_users;
		spinlock_unlock(&disk->lifetime_lock);
		if(openers)openers--;
		log_error("%s: loop state openers=%u in_flight=%u probes=%u claimed=%u",
			operation,openers,in_flight,probe_users,
			(unsigned)blk_claimed(disk));
	}
	file_close(device);
}

static int loop_object_call(const char*path,const char*name,
	const void*request,size_t request_len,file*const*files,size_t nfiles,
	size_t*out_len){
	int32_t status=0;
	int r=ipcbus_kconn_call_files(NULL,path,name,request,request_len,files,
		nfiles,reply,sizeof(reply),out_len,&status,0);
	if(out_len){
		reply_len=*out_len;
		if(!r&&!status){
			const char*loop_path=NULL;
			if(!strcmp(name,"Configure"))loop_path=path;
			else if(!strcmp(name,"Create")){
				ipcbus_view result=ipcbus_view_root(reply,*out_len,NULL);
				loop_path=ipcbus_view_string(
					ipcbus_view_get(result,"path"),NULL);
			}
			if(loop_path)loop_test_stop_block_probe(loop_path);
		}
	}
	return r?:status<0?-status:0;
}

static int loop_object_call_bus(const char*path,const char*name,
	const void*request,size_t request_len,uint32_t uid,uint64_t bus,
	size_t*out_len){
	ipcbus_method*m=NULL;
	perm_cred cred={.uid=uid,.bus=bus,.caps=uid?0:NS_CAP_FULL};
	task*t=task_current();
	security_subject_capture(t,&cred.security);
	int32_t status=0;
	ipcbus_kcall kc={.req=request,.req_len=request_len,.kreply=reply,
		.cap=sizeof(reply),.cred=&cred};
	kc.who.uid=uid;
	kc.who.ruid=uid;
	kc.who.caps=cred.caps;
	kc.who.initial_user_namespace=true;
	kc.who.bus=bus;
	if(t)kc.who.pid=kc.who.tgid=t->pid;
	int r=ipcbus_call_lookup(path,name,&cred,&m);
	if(!r){
		r=kmethod_invoke(m,&kc,&status);
		ipcbus_method_put(m);
	}
	if(!r&&out_len){*out_len=kc.reply_len;reply_len=kc.reply_len;}
	return r?:status<0?-status:0;
}

static int loop_object_get(const char*path,const char*name,ipcbus_view*out){
	size_t len;
	int r=ipcbus_kproperty_get(path,name,system_value,sizeof(system_value),
		&len,NULL);
	if(r)return r;
	*out=ipcbus_view_root(system_value,len,NULL);
	return 0;
}

static int loop_object_request(ipcbus_writer*w,int64_t instance,
	unsigned mask,int64_t offset,int64_t limit,int64_t block,
	bool read_only,bool autoclear,bool direct_io){
	ipcbus_writer_init(w,NULL,0);
	ipcbus_write_map_begin(w);
	if(instance>0){
		ipcbus_write_key(w,"instance");ipcbus_write_int(w,instance);
	}
	if(mask&LOOP_REQ_BACKING){
		ipcbus_write_key(w,"backing");ipcbus_write_fd(w,0);
	}
	if(mask&LOOP_REQ_OFFSET){
		ipcbus_write_key(w,"offset_bytes");ipcbus_write_int(w,offset);
	}
	if(mask&LOOP_REQ_LIMIT){
		ipcbus_write_key(w,"size_limit_bytes");ipcbus_write_int(w,limit);
	}
	if(mask&LOOP_REQ_BLOCK){
		ipcbus_write_key(w,"logical_block_bytes");ipcbus_write_int(w,block);
	}
	if(mask&LOOP_REQ_RO){
		ipcbus_write_key(w,"read_only");ipcbus_write_bool(w,read_only);
	}
	if(mask&LOOP_REQ_AC){
		ipcbus_write_key(w,"autoclear");ipcbus_write_bool(w,autoclear);
	}
	if(mask&LOOP_REQ_DIO){
		ipcbus_write_key(w,"direct_io");ipcbus_write_bool(w,direct_io);
	}
	if(mask&LOOP_REQ_PRIVATE){
		ipcbus_write_key(w,"private_copy");ipcbus_write_bool(w,true);
	}
	ipcbus_write_map_end(w);
	return w->error;
}

static uint64_t loop_object_request_buf[2048];

static int loop_object_finish(ipcbus_writer*w,const void**data,size_t*len){
	const void*source;
	size_t size;
	int r=w->error;
	if(!r)r=ipcbus_writer_finish(w,&source,&size);
	if(!r&&size>sizeof(loop_object_request_buf))r=EMSGSIZE;
	else if(!r)memcpy(loop_object_request_buf,source,size);
	ipcbus_writer_fini(w);
	if(!r){
		*data=loop_object_request_buf;
		*len=size;
	}
	return r;
}

static int loop_object_leaf(unsigned index,char*out,size_t size){
	return snprintf(out,size,"%s/loop%u",loop_object_root,index)>=
		(int)size?ENAMETOOLONG:0;
}

static bool loop_object_configured(const char*path){
	ipcbus_view backing;
	bool configured=false;
	if(loop_object_get(path,"Backing",&backing))return false;
	if(!ipcbus_view_bool(ipcbus_view_get(backing,"configured"),&configured))
		return false;
	return configured;
}

static int loop_object_free_leaf(char*out,size_t size,int64_t*instance){
	char path[64];
	ipcbus_view backing,value;
	int64_t number;
	for(unsigned i=0;i<16;i++){
		if(loop_object_leaf(i,path,sizeof(path)))continue;
		if(loop_object_get(path,"Backing",&backing))continue;
		if(loop_object_configured(path))continue;
		if(loop_object_get(path,"Instance",&value))continue;
		if(!ipcbus_view_int(value,&number))continue;
		if(strlcpy(out,path,size)>=size)return ENAMETOOLONG;
		*instance=number;
		return 0;
	}
	return ENOSPC;
}

static void loop_sysfs_rollback_test(file*backing,file*control);

static void loop_generic_block_ioctl_view(file*disk,mm_struct*mm,
	uintn_t address,uint64_t expected_size,bool partition){
	install_block_target_info info={0};
	install_block_claim claim={.offset=0,.length=BLOCK_SECTOR_SIZE};
	uint64_t size=0,range[]={0,BLOCK_SECTOR_SIZE};
	int block=0,read_only=0,setting=1,reset=0,discard_r;
	intn_t result=-1;
	check(!file_ioctl(disk,BLKGETSIZE64,address,mm,&result)&&
		!mm_copy_from_user(mm,&size,address,sizeof(size))&&
		size==expected_size,
		partition?"BLKGETSIZE64 works on a loop partition":
		"BLKGETSIZE64 works on a loop device");
	check(!file_ioctl(disk,BLKSSZGET,address,mm,&result)&&
		!mm_copy_from_user(mm,&block,address,sizeof(block))&&
		block==BLOCK_SECTOR_SIZE,
		partition?"BLKSSZGET works on a loop partition":
		"BLKSSZGET works on a loop device");
	check(!file_ioctl(disk,BLKROGET,address,mm,&result)&&
		!mm_copy_from_user(mm,&read_only,address,sizeof(read_only))&&
		!read_only,
		partition?"BLKROGET works on a loop partition":
		"BLKROGET works on a loop device");
	{
		intn_t r=EACCES;
		check(!mm_write_user(mm,address,&setting,sizeof(setting))&&
			(r=file_ioctl(disk,BLKROSET,address,mm,&result))==EACCES,
			partition?"BLKROSET without CAP_SYS_ADMIN returns EACCES on a loop partition":
			"BLKROSET without CAP_SYS_ADMIN returns EACCES on a loop device");
		if(r!=EACCES){
			(void)mm_write_user(mm,address,&reset,sizeof(reset));
			(void)file_ioctl(disk,BLKROSET,address,mm,&result);
		}
		check(!file_ioctl(disk,BLKROGET,address,mm,&result)&&
			!mm_copy_from_user(mm,&read_only,address,sizeof(read_only))&&
			!read_only,
			partition?"BLKROSET denial leaves a loop partition read-write":
			"BLKROSET denial leaves a loop device read-write");
	}
	{
		task*self=task_current();
		mm_struct*saved_mm=self?self->mm:NULL;
		uint64_t saved_effective=self?self->cap_effective:0;
		uint64_t saved_permitted=self?self->cap_permitted:0;
		bool good;
		if(self){
			self->mm=mm;
			self->cap_effective|=1ULL<<NS_CAP_SYS_ADMIN;
			self->cap_permitted|=1ULL<<NS_CAP_SYS_ADMIN;
		}
		setting=1;
		good=self&&!mm_write_user(mm,address,&setting,sizeof(setting))&&
			!file_ioctl(disk,BLKROSET,address,mm,&result)&&
			!file_ioctl(disk,BLKROGET,address,mm,&result)&&
			!mm_copy_from_user(mm,&read_only,address,sizeof(read_only))&&
			read_only;
		check(good,
			partition?"BLKROSET with CAP_SYS_ADMIN marks a loop partition read-only":
			"BLKROSET with CAP_SYS_ADMIN marks a loop device read-only");
		setting=0;
		good=self&&!mm_write_user(mm,address,&setting,sizeof(setting))&&
			!file_ioctl(disk,BLKROSET,address,mm,&result)&&
			!file_ioctl(disk,BLKROGET,address,mm,&result)&&
			!mm_copy_from_user(mm,&read_only,address,sizeof(read_only))&&
			!read_only;
		check(good,
			partition?"BLKROSET with CAP_SYS_ADMIN restores a loop partition":
			"BLKROSET with CAP_SYS_ADMIN restores a loop device");
		if(self){
			self->cap_effective=saved_effective;
			self->cap_permitted=saved_permitted;
			self->mm=saved_mm;
		}
	}
	check(!mm_write_user(mm,address,range,sizeof(range))&&
		((discard_r=file_ioctl(disk,BLKDISCARD,address,mm,&result))==0||
			discard_r==EACCES||discard_r==ENOTSUP),
		partition?"BLKDISCARD reaches the generic block layer on a loop partition":
		"BLKDISCARD reaches the generic block layer on a loop device");
	check(!file_ioctl(disk,INSTALL_BLOCK_QUERY,address,mm,&result)&&
		!mm_copy_from_user(mm,&info,address,sizeof(info))&&
		info.version==INSTALL_BLOCK_QUERY_VERSION&&
		info.capacity_bytes==expected_size&&
		info.number==(partition?1U:0U),
		partition?"INSTALL_BLOCK_QUERY works on a loop partition":
		"INSTALL_BLOCK_QUERY works on a loop device");
	check(!mm_write_user(mm,address,&claim,sizeof(claim))&&
		!file_ioctl(disk,INSTALL_BLOCK_CLAIM,address,mm,&result)&&
		!file_ioctl(disk,INSTALL_BLOCK_RELEASE,0,mm,&result),
		partition?"INSTALL_BLOCK_CLAIM/RELEASE work on a loop partition":
		"INSTALL_BLOCK_CLAIM/RELEASE work on a loop device");
}

static void loop_generic_block_ioctl_tests(mm_struct*mm,uintn_t address){
	uint8_t mbr[BLOCK_SECTOR_SIZE]={0};
	struct loop_config config={0};
	file*control=NULL,*backing=NULL,*whole=NULL,*partition=NULL;
	gendisk*disk;
	int fd=-1,number=-1,r;
	intn_t result=-1;
	char name[FILE_NAME_MAX],part_name[FILE_NAME_MAX];
	if(!mm)return;
	r=shmem_file_create("loop-generic-ioctl",32U*BLOCK_SECTOR_SIZE,
		FILE_READ|FILE_WRITE,&backing);
	check(!r,"create a backing for generic loop ioctls");
	if(r)goto out;
	mbr[446U+4U]=0x83U;
	mbr[446U+8U]=1U;
	mbr[446U+12U]=8U;
	mbr[510U]=0x55U,mbr[511U]=0xaaU;
	check(!file_pwrite(backing,0,mbr,sizeof(mbr)),
		"write a partition table for generic loop ioctls");
	r=file_open(NULL,&control,"/dev/loop-control",FILE_RW);
	check(!r,"open loop-control for generic loop ioctls");
	if(r)goto out;
	r=file_ioctl(control,LOOP_CTL_GET_FREE,0,NULL,&result);
	check(!r&&result>=0&&result<LOOP_LIMIT,
		"allocate a loop for generic block ioctls");
	if(r||result<0||result>=LOOP_LIMIT)goto out;
	number=(int)result;
	snprintf(name,sizeof(name),"/dev/loop%d",number);
	snprintf(part_name,sizeof(part_name),"%s1",name);
	fd=fd_install(file_ref(backing),0,0);
	check(fd>=0,"install the generic loop backing FD");
	if(fd<0)goto out;
	r=file_open(NULL,&whole,name,FILE_RW);
	check(!r,"open the loop device for generic block ioctls");
	if(r)goto out;
	config.fd=(uint32_t)fd;
	config.info.lo_flags=LO_FLAGS_PARTSCAN;
	r=mm_write_user(mm,address,&config,sizeof(config));
	if(!r)r=file_ioctl(whole,LOOP_CONFIGURE,address,mm,&result);
	check(!r,
		"configure a partitioned loop for generic block ioctls");
	if(r)goto out;
	if((disk=blk_file_disk(whole)))blk_disk_probe_stop(disk);
	loop_generic_block_ioctl_view(whole,mm,address,32U*BLOCK_SECTOR_SIZE,false);
	file_close(whole);
	whole=NULL;
	check(!file_open(NULL,&partition,part_name,FILE_RW),
		"open the loop partition for generic block ioctls");
	if(!partition)goto out;
	loop_generic_block_ioctl_view(partition,mm,address,8U*BLOCK_SECTOR_SIZE,true);
out:
	if(partition)file_close(partition);
	if(whole){
		file_close(whole);
	}
	if(number>=0){
		int detach_result=loop_detach(name+5);
		for(unsigned retry=0;detach_result==EBUSY&&retry<100;retry++){
			task_msleep(10);
			detach_result=loop_detach(name+5);
		}
		check(!detach_result,
			"detach the generic loop after closing its views");
	}
	if(fd>=0)fd_close(fd);
	if(control)file_close(control);
	if(backing)file_close(backing);
}

static int loop_ctl_remove_retry(file*control,unsigned index,intn_t*result){
	int r=EBUSY;
	for(unsigned tries=0;tries<100;tries++){
		r=file_ioctl(control,LOOP_CTL_REMOVE,(uint64_t)index,NULL,result);
		if(r!=EBUSY)break;
		task_msleep(1);
	}
	if(r)log_debug("loop-control remove %u returns %s",index,strerror(r));
	return r;
}

/* Whether a Runtime still takes the named disk as the boot media it was created over. */
static __attribute__((noinline)) bool boot_media_current(efi_domain*domain,const char*name){
	blk_disk_record record;
	gendisk*disk=blk_disk_get_by_name(name);
	bool current=disk&&!blk_disk_record_get(disk,&record)&&efi_vm_media_current(domain,disk,&record);
	if(disk)blk_disk_put(disk);
	return current;
}

/* A Runtime with boot media sees that disk alone, never the host's others. */
static __attribute__((noinline)) bool boot_media_alone(efi_domain*domain){
	blk_disk_record records[1];
	size_t written=0,total=0;
	return !efi_media_snapshot(domain,records,ARRAY_SIZE(records),&written,&total)&&
		total==1&&written==1&&records[0].id==domain->vm_boot_disk;
}

static __attribute__((noinline)) void boot_media_release(efi_domain*domain){
	if(!domain)return;
	(void)efi_domain_destroy(domain);
	efi_domain_unref(domain);
}

static void loop_linux_ioctl_tests(file*backing){
	file*control=NULL,*loop=NULL,*second=NULL,*third_open=NULL,*unbound=NULL;
	file*change_loop=NULL,*change_backing=NULL,*change_odd=NULL,*change_wrong=NULL;
	mm_struct*mm=NULL;
	task*current=task_current();
	fd_table*saved_files=current?current->files:NULL;
	bool own_files=false;
	uintn_t address=0x5c000000U;
	int backing_fd=-1,number=-1,added=-1,change_fd=-1,odd_fd=-1,wrong_fd=-1;
	int control_fd=-1;
	int change_number=-1;
	intn_t result=-1;
	char name[FILE_NAME_MAX],change_name[FILE_NAME_MAX];
	static char sysfs_path[FILE_PATH_MAX],collision_path[FILE_PATH_MAX];
	static char sysfs_value[FILE_PATH_MAX],backing_path[FILE_PATH_MAX];
	struct loop_config config={0};
	struct loop_config change_config={0};
	struct loop_info64 status={0};
	struct loop_backing_info backing_info;
	uint8_t change_data[BLOCK_SECTOR_SIZE],change_readback[BLOCK_SECTOR_SIZE];
	sysfs_attribute collision={0};
	void*direct_buffer=NULL;
	bool collision_registered=false;
	int r;
	if(!backing)return;
	if(current&&!current->files){
		current->files=fdtable_new();
		own_files=current->files!=NULL;
	}
	check(current&&current->files,"create a descriptor table for loop ioctls");
	if(!current||!current->files)goto out;
	r=file_open(NULL,&control,"/dev/loop-control",FILE_RW);
	check(!r,"open Linux loop-control device");
	if(r)goto out;
	r=file_ioctl(control,LOOP_CTL_GET_FREE,0,NULL,&result);
	check(!r&&result>=0&&result<LOOP_LIMIT,
		"LOOP_CTL_GET_FREE returns an available index");
	check(file_ioctl(control,0x4c99,0,NULL,&result)==ENOSYS,
		"unknown loop-control commands return ENOSYS");
	if(r||result<0||result>=LOOP_LIMIT)goto out;
	number=(int)result;
	snprintf(name,sizeof(name),"/dev/loop%d",number);
	r=file_open(NULL,&loop,name,FILE_RW);
	check(!r,"open the loop device returned by GET_FREE");
	if(r)goto out;
	r=file_ioctl(control,LOOP_CTL_GET_FREE,0,NULL,&result);
	check(!r&&result>=0&&result<LOOP_LIMIT&&result!=number,
		"LOOP_CTL_GET_FREE skips an open unbound loop");
	snprintf(sysfs_path,sizeof(sysfs_path),"/sys/block/loop%d/loop/backing_file",number);
	snprintf(collision_path,sizeof(collision_path),"/block/loop%d/loop/backing_file",number);
	check(file_open(NULL,&unbound,sysfs_path,FILE_READ)==ENOENT,
		"unbound loop has no loop sysfs attributes");
	if(unbound){file_close(unbound);unbound=NULL;}
	backing_fd=fd_install(file_ref(backing),0,0);
	check(backing_fd>=0,"install the backing FD for LOOP_CONFIGURE");
	if(backing_fd<0)goto out;
	mm=mm_new();
	check(mm&&!mm_map_area(mm,address,PAGE_SIZE,VM_READ|VM_WRITE,
		VM_PRIVATE|VM_ANON,NULL,0),"map loop ioctl argument memory");
	if(!mm||mm_write_user(mm,address,&config,sizeof(config)))goto out;
	file_close(loop);
	loop=NULL;
	loop_generic_block_ioctl_tests(mm,address);
	r=file_open(NULL,&loop,name,FILE_RW);
	check(!r,"reopen the loop after generic block ioctl tests");
	if(r)goto out;
	r=file_open(NULL,&unbound,sysfs_path,FILE_READ);
	check(r==ENOENT,
		"generic loop detach removes sysfs attributes before slot reuse");
	if(unbound){file_close(unbound);unbound=NULL;}
	config.fd=(uint32_t)backing_fd;
	config.info.lo_flags=LO_FLAGS_DIRECT_IO;
	config.info.lo_sizelimit=UINT64_MAX;
	check(!mm_write_user(mm,address,&config,sizeof(config))&&
		file_ioctl(loop,LOOP_CONFIGURE,address,mm,&result)==EOVERFLOW,
		"LOOP_CONFIGURE rejects an overflowing size limit");
	config.info.lo_sizelimit=0;
	collision=(sysfs_attribute){
		.path=collision_path,.mode=0444,.read=loop_test_empty_sysfs_read};
	r=sysfs_register_attribute(&collision);
	if(r)log_error("loop sysfs collision registration returned %d for %s",
		r,collision_path);
	check(!r,"reserve a loop sysfs path to force registration rollback");
	collision_registered=!r;
	if(r)goto out;
	check(collision_registered&&
		!mm_write_user(mm,address,&config,sizeof(config))&&
		file_ioctl(loop,LOOP_CONFIGURE,address,mm,&result)==EEXIST&&
		!loop_backing_info(name+5,&backing_info)&&!backing_info.configured,
		"failed loop sysfs publication rolls back the complete configuration");
	if(collision_registered){
		check(!sysfs_unregister_attribute(&collision),
			"release the forced loop sysfs collision");
		collision_registered=false;
	}
	loop_sysfs_rollback_test(backing,control);
	config.info.lo_offset=1;
	check(!mm_write_user(mm,address,&config,sizeof(config))&&
		!file_ioctl(loop,LOOP_CONFIGURE,address,mm,&result),
		"unaligned LOOP_CONFIGURE falls back to buffered I/O");
	memzero(&status,sizeof(status));
	check(!file_ioctl(loop,LOOP_GET_STATUS64,address,mm,&result)&&
		!mm_copy_from_user(mm,&status,address,sizeof(status))&&
		!(status.lo_flags&LO_FLAGS_DIRECT_IO),
		"LOOP_GET_STATUS64 reports the downgraded direct-I/O flag");
	check(!file_ioctl(loop,LOOP_CLR_FD,0,NULL,&result),
		"clear the loop after checking direct-I/O fallback");
	file_close(loop),loop=NULL;
	selftest_wait_while(!loop_backing_info(name+5,&backing_info)&&
		backing_info.configured)task_msleep(1);
	check(!file_open(NULL,&loop,name,FILE_RW),
		"reopen the loop after direct-I/O fallback");
	memzero(&config,sizeof(config));
	config.fd=(uint32_t)backing_fd;
	config.info.lo_flags=LO_FLAGS_DIRECT_IO;
	check(!mm_write_user(mm,address,&config,sizeof(config))&&
		!file_ioctl(loop,LOOP_CONFIGURE,address,mm,&result),
		"LOOP_CONFIGURE binds the backing FD");
	if(gendisk*disk=blk_file_disk(loop))blk_disk_probe_stop(disk);
	if(file_ioctl(loop,LOOP_GET_STATUS64,address,mm,&result)||
		mm_copy_from_user(mm,&status,address,sizeof(status)))goto out;
	check(status.lo_number==(uint32_t)number&&status.lo_inode==backing->ino,
		"LOOP_GET_STATUS64 reports the configured backing");
	check(status.lo_flags&LO_FLAGS_DIRECT_IO,
		"LOOP_CONFIGURE reports effective direct I/O");
	direct_buffer=memalign(BLOCK_SECTOR_SIZE,BLOCK_SECTOR_SIZE);
	check(direct_buffer&&file_pread(loop,0,direct_buffer,BLOCK_SECTOR_SIZE)==0,
		"direct loop I/O uses an aligned backing request");
	check(!file_ioctl(loop,LOOP_SET_DIRECT_IO,1,NULL,&result),
		"LOOP_SET_DIRECT_IO enables supported direct I/O");
	check(!file_open(NULL,&unbound,name,FILE_READ)&&
		file_ioctl(unbound,LOOP_SET_BLOCK_SIZE,4096,NULL,&result)==EPERM,
		"LOOP_SET_BLOCK_SIZE rejects a read-only opener without capability");
	if(unbound){file_close(unbound);unbound=NULL;}
	{
		install_block_claim claim={.offset=0,.length=BLOCK_SECTOR_SIZE};
		file*claim_file=NULL;
		gendisk*disk=blk_file_disk(loop);
		bool claimed=false;
		check(disk&&!blk_claimed(disk),
			"the loop is unclaimed before the block claim test");
		if(disk&&!file_open(NULL,&claim_file,name,FILE_RW)&&
			!mm_write_user(mm,address,&claim,sizeof(claim))&&
			!file_ioctl(claim_file,INSTALL_BLOCK_CLAIM,address,mm,&result))
			claimed=true;
		check(claimed,"hold a block claim for LOOP_SET_BLOCK_SIZE");
		if(claimed){
			check(disk&&blk_claimed(disk),
				"blk_claimed reports the installed block claim");
			check(file_ioctl(loop,LOOP_SET_BLOCK_SIZE,BLOCK_SECTOR_SIZE,NULL,&result)==EBUSY,
				"LOOP_SET_BLOCK_SIZE rejects an equal-size change while claimed");
			check(file_ioctl(loop,LOOP_SET_BLOCK_SIZE,4096,NULL,&result)==EBUSY,
				"LOOP_SET_BLOCK_SIZE rejects a different size while claimed");
			r=file_ioctl(claim_file,LOOP_SET_BLOCK_SIZE,BLOCK_SECTOR_SIZE,NULL,&result);
			if(r)log_error("LOOP_SET_BLOCK_SIZE holder same-size returned %d",r);
			check(!r,
				"LOOP_SET_BLOCK_SIZE allows the block claim holder at the same size");
			r=file_ioctl(claim_file,LOOP_SET_BLOCK_SIZE,4096,NULL,&result);
			if(r)log_error("LOOP_SET_BLOCK_SIZE holder 4096 returned %d",r);
			int info_result=loop_backing_info(name+5,&backing_info);
			if(info_result||backing_info.logical_block_bytes!=4096)
				log_error("loop block size state r=%d info=%d configured=%u block=%u",
					r,info_result,(unsigned)backing_info.configured,
					backing_info.logical_block_bytes);
			check(!r&&!info_result&&
				backing_info.logical_block_bytes==4096,
				"LOOP_SET_BLOCK_SIZE allows the block claim holder to change size");
			r=file_ioctl(claim_file,LOOP_SET_BLOCK_SIZE,BLOCK_SECTOR_SIZE,NULL,&result);
			if(r)log_error("LOOP_SET_BLOCK_SIZE holder restore returned %d",r);
			info_result=loop_backing_info(name+5,&backing_info);
			if(info_result||backing_info.logical_block_bytes!=BLOCK_SECTOR_SIZE)
				log_error("loop block restore state r=%d info=%d configured=%u block=%u",
					r,info_result,(unsigned)backing_info.configured,
					backing_info.logical_block_bytes);
			check(!r&&!info_result&&
				backing_info.logical_block_bytes==BLOCK_SECTOR_SIZE,
				"LOOP_SET_BLOCK_SIZE restores the block claim holder's size");
			check(!file_ioctl(claim_file,INSTALL_BLOCK_RELEASE,0,mm,&result),
				"release the block claim for LOOP_SET_BLOCK_SIZE");
			check(disk&&!blk_claimed(disk),
				"blk_claimed clears after the block claim is released");
		}
		if(claim_file&&disk){
			install_block_claim range={.offset=0,.length=BLOCK_SECTOR_SIZE};
			bool whole_held=false,range_held=false;
			if(!blk_claim(disk,claim_file))whole_held=true;
			check(whole_held,
				"hold a whole-disk claim for the symmetric range test");
			if(whole_held){
				if(!mm_write_user(mm,address,&range,sizeof(range))&&
					!file_ioctl(claim_file,INSTALL_BLOCK_CLAIM,address,mm,&result))
					range_held=true;
				check(range_held,
					"a whole-disk claim holder can add a range claim");
				if(range_held)check(!file_ioctl(claim_file,INSTALL_BLOCK_RELEASE,0,mm,&result),
					"release the symmetric range claim");
				blk_release(disk,claim_file);
				check(!blk_claimed(disk),
					"the symmetric whole and range claims are released");
			}
		}
		if(claim_file)file_close(claim_file);
	}
	check(file_ioctl(loop,LOOP_SET_BLOCK_SIZE,513,NULL,&result)==EINVAL,
		"LOOP_SET_BLOCK_SIZE rejects a non-power-of-two block size");
	r=file_ioctl(loop,LOOP_SET_BLOCK_SIZE,4096,NULL,&result);
	int info_result=loop_backing_info(name+5,&backing_info);
	if(info_result||backing_info.logical_block_bytes!=4096)
		log_error("loop block size state without claim r=%d info=%d configured=%u block=%u",
			r,info_result,(unsigned)backing_info.configured,
			backing_info.logical_block_bytes);
	check(!r&&!info_result&&
		backing_info.logical_block_bytes==4096,
		"LOOP_SET_BLOCK_SIZE updates the reported logical block size");
	r=file_ioctl(loop,LOOP_SET_BLOCK_SIZE,BLOCK_SECTOR_SIZE,NULL,&result);
	info_result=loop_backing_info(name+5,&backing_info);
	if(info_result||backing_info.logical_block_bytes!=BLOCK_SECTOR_SIZE)
		log_error("loop sector size restore state r=%d info=%d configured=%u block=%u",
			r,info_result,(unsigned)backing_info.configured,
			backing_info.logical_block_bytes);
	check(!r&&!info_result&&
		backing_info.logical_block_bytes==BLOCK_SECTOR_SIZE,
		"LOOP_SET_BLOCK_SIZE restores the sector block size");
	memset(change_data,0xa5,sizeof(change_data));
	check(!shmem_file_create("loop-change-backing",4096,
		FILE_READ|FILE_WRITE,&change_backing)&&
		!file_pwrite(change_backing,0,change_data,sizeof(change_data)),
		"create a replacement loop backing");
	if(change_backing){
		change_fd=fd_install(file_ref(change_backing),0,0);
		check(change_fd>=0,"install the replacement backing FD");
	}
	check(file_ioctl(loop,LOOP_CHANGE_FD,(uint64_t)backing_fd,NULL,&result)==EINVAL,
		"LOOP_CHANGE_FD rejects a writable loop");
	check(!file_ioctl(control,LOOP_CTL_GET_FREE,0,NULL,&result)&&
		result>=0&&result<LOOP_LIMIT,"allocate a loop for LOOP_CHANGE_FD");
	if(result>=0&&result<LOOP_LIMIT){
		change_number=(int)result;
		snprintf(change_name,sizeof(change_name),"/dev/loop%d",change_number);
		check(!file_open(NULL,&change_loop,change_name,FILE_READ),
			"open a read-only loop for LOOP_CHANGE_FD");
		if(change_loop){
			check(!file_open(NULL,&change_odd,"/tmp/loop-change-odd.img",FILE_RW|FILE_CREATE|FILE_EXCL)&&
				!file_truncate(change_odd,4097),
				"create a replacement backing with one trailing byte");
			if(change_odd)odd_fd=fd_install(file_ref(change_odd),0,0);
			check(odd_fd>=0,
				"install the 4097-byte loop backing FD");
			change_config.fd=(uint32_t)odd_fd;
			change_config.info.lo_flags=LO_FLAGS_READ_ONLY;
			change_config.info.lo_sizelimit=0;
			check(!mm_write_user(mm,address,&change_config,sizeof(change_config))&&
				!file_ioctl(change_loop,LOOP_CONFIGURE,address,mm,&result),
				"bind a read-only loop for LOOP_CHANGE_FD sector comparison");
			gendisk*boot=blk_disk_get_by_name(change_name+5);
			check(boot&&blk_readonly_ram_loop(boot),
				"a read-only loop over a regular tmpfs file can supply boot media");
			if(boot)blk_disk_put(boot);
			errno=0;
			efi_domain*refused=efi_domain_create_media(6,EFI_EXECUTION_EL0,EFI_HANDOFF_KEXEC,0,name+5);
			check(!refused&&errno==EPERM,
				"a kexec Runtime refuses a writable loop as boot media");
			boot_media_release(refused);
			efi_domain*media=efi_domain_create_media(6,EFI_EXECUTION_EL0,EFI_HANDOFF_KEXEC,0,change_name+5);
			check(media&&boot_media_current(media,change_name+5)&&boot_media_alone(media),
				"a kexec Runtime boots from a read-only tmpfs loop and sees it alone");
			check(change_fd>=0&&odd_fd>=0&&
				!file_ioctl(change_loop,LOOP_CHANGE_FD,(uint64_t)change_fd,
				NULL,&result),
				"LOOP_CHANGE_FD accepts 4096 and 4097 byte backings with equal sectors");
			boot=blk_disk_get_by_name(change_name+5);
			check(boot&&!blk_readonly_ram_loop(boot),
				"switching away from a tmpfs file revokes boot media eligibility");
			if(boot)blk_disk_put(boot);
			check(media&&!boot_media_current(media,change_name+5),
				"the kexec Runtime loses its boot media once the backing is switched");
			boot_media_release(media);
			errno=0;
			refused=efi_domain_create_media(6,EFI_EXECUTION_EL0,EFI_HANDOFF_KEXEC,0,change_name+5);
			check(!refused&&errno==EPERM,
				"a kexec Runtime refuses a read-only loop whose backing left tmpfs");
			boot_media_release(refused);
			check(!file_pread(change_loop,0,change_readback,sizeof(change_readback))&&
				!memcmp(change_readback,change_data,sizeof(change_readback)),
				"LOOP_CHANGE_FD exposes the replacement contents");
			check(!shmem_file_create("loop-change-small",512,
				FILE_READ|FILE_WRITE,&change_wrong),
				"create a wrong-size replacement backing");
			if(change_wrong)wrong_fd=fd_install(file_ref(change_wrong),0,0);
			check(wrong_fd>=0&&file_ioctl(change_loop,(uint64_t)LOOP_CHANGE_FD,
				(uint64_t)wrong_fd,NULL,&result)==EINVAL,
				"LOOP_CHANGE_FD rejects a different-size backing");
		control_fd=fd_install(file_ref(control),0,0);
		check(control_fd>=0&&file_ioctl(change_loop,LOOP_CHANGE_FD,
			(uint64_t)control_fd,
				NULL,&result)==EINVAL,
				"LOOP_CHANGE_FD rejects a different backing type");
		}
	}
	check(!file_ioctl(loop,LOOP_SET_DIRECT_IO,0,NULL,&result)&&
		!file_ioctl(loop,LOOP_GET_STATUS64,address,mm,&result)&&
		!mm_copy_from_user(mm,&status,address,sizeof(status))&&
		!(status.lo_flags&LO_FLAGS_DIRECT_IO),
		"LOOP_SET_DIRECT_IO clears the effective flag");
	{
		static const char*const attrs[]={"offset","sizelimit","autoclear","partscan","dio"};
		static char attr_path[FILE_PATH_MAX],expected[64];
		uint64_t values[]={status.lo_offset,status.lo_sizelimit,
			!!(status.lo_flags&LO_FLAGS_AUTOCLEAR),!!(status.lo_flags&LO_FLAGS_PARTSCAN),
			!!(status.lo_flags&LO_FLAGS_DIRECT_IO)};
		for(unsigned i=0;i<ARRAY_SIZE(attrs);i++){
			snprintf(attr_path,sizeof(attr_path),"/sys/block/loop%d/loop/%s",number,attrs[i]);
			sysfs_text(attr_path,sysfs_value,sizeof(sysfs_value));
			if(strlen(sysfs_value)&&sysfs_value[strlen(sysfs_value)-1]=='\n')
				sysfs_value[strlen(sysfs_value)-1]=0;
			snprintf(expected,sizeof(expected),"%llu",(unsigned long long)values[i]);
			check(!strcmp(sysfs_value,expected),"loop sysfs value matches LOOP_GET_STATUS64");
		}
	}
	check(file_get_path(backing,backing_path,sizeof(backing_path)),
		"resolve the backing path for sysfs checks");
	if(!file_get_path(backing,backing_path,sizeof(backing_path)))goto out;
	sysfs_text(sysfs_path,sysfs_value,sizeof(sysfs_value));
	if(strlen(sysfs_value)&&sysfs_value[strlen(sysfs_value)-1]=='\n')
		sysfs_value[strlen(sysfs_value)-1]=0;
	check(!strcmp(sysfs_value,backing_path),"sysfs backing_file reports the real path");
	status.lo_file_name[0]='x';
	check(!mm_write_user(mm,address,&status,sizeof(status))&&
		!file_ioctl(loop,LOOP_SET_STATUS64,address,mm,&result),
		"LOOP_SET_STATUS64 updates the backing name");
	check(file_get_path(backing,backing_path,sizeof(backing_path)),
		"resolve the backing path after setting a custom name");
	sysfs_text(sysfs_path,sysfs_value,sizeof(sysfs_value));
	if(strlen(sysfs_value)&&sysfs_value[strlen(sysfs_value)-1]=='\n')
		sysfs_value[strlen(sysfs_value)-1]=0;
	check(!strcmp(sysfs_value,backing_path),"custom name keeps real sysfs backing path");
	memzero(&status,sizeof(status));
	check(!mm_write_user(mm,address,&status,sizeof(status))&&
		!file_ioctl(loop,LOOP_SET_STATUS64,address,mm,&result)&&
		!file_ioctl(loop,LOOP_GET_STATUS64,address,mm,&result)&&
		!mm_copy_from_user(mm,&status,address,sizeof(status))&&
		!status.lo_file_name[0],"LOOP_SET_STATUS64 clears an empty backing name");
	status.lo_flags=LO_FLAGS_READ_ONLY|LO_FLAGS_DIRECT_IO;
	check(!mm_write_user(mm,address,&status,sizeof(status))&&
		!file_ioctl(loop,LOOP_SET_STATUS64,address,mm,&result),
		"LOOP_SET_STATUS64 ignores non-settable flags");
	memzero(&status,sizeof(status));
	check(!file_ioctl(loop,LOOP_GET_STATUS64,address,mm,&result)&&
		!mm_copy_from_user(mm,&status,address,sizeof(status))&&
			!(status.lo_flags&LO_FLAGS_READ_ONLY)&&
			!(status.lo_flags&LO_FLAGS_DIRECT_IO),
			"LOOP_SET_STATUS64 preserves read-only and direct-I/O state");
	memzero(&status,sizeof(status));
	status.lo_sizelimit=1024;
	check(!mm_write_user(mm,address,&status,sizeof(status))&&
		!file_ioctl(loop,LOOP_SET_STATUS64,address,mm,&result),
		"LOOP_SET_STATUS64 applies a size limit");
	memzero(&status,sizeof(status));
	check(!file_ioctl(loop,LOOP_SET_CAPACITY,0,NULL,&result)&&
		!file_ioctl(loop,LOOP_GET_STATUS64,address,mm,&result)&&
		!mm_copy_from_user(mm,&status,address,sizeof(status))&&
		status.lo_sizelimit==1024,
		"LOOP_SET_CAPACITY preserves the size limit");
	check(file_ioctl(loop,0x4c99,address,mm,&result)==ENOTTY,
		"unknown loop ioctl falls through to the generic block layer");
	{
		struct loop_info old={0};
		old.lo_offset=-1;
		check(!mm_write_user(mm,address,&old,sizeof(old))&&
			file_ioctl(loop,LOOP_SET_STATUS,address,mm,&result)==EOVERFLOW,
			"legacy LOOP_SET_STATUS rejects a negative offset");
		memzero(&status,sizeof(status));
		status.lo_offset=INT64_MAX;
		check(!mm_write_user(mm,address,&status,sizeof(status))&&
			!file_ioctl(loop,LOOP_SET_STATUS64,address,mm,&result)&&
			file_ioctl(loop,LOOP_GET_STATUS,address,mm,&result)==EOVERFLOW,
			"legacy LOOP_GET_STATUS rejects an overflowing offset");
		memzero(&status,sizeof(status));
		status.lo_offset=0;
		status.lo_sizelimit=(uint64_t)INT_MAX+1U;
		check(!mm_write_user(mm,address,&status,sizeof(status))&&
			!file_ioctl(loop,LOOP_SET_STATUS64,address,mm,&result)&&
			!file_ioctl(loop,LOOP_GET_STATUS,address,mm,&result),
			"legacy LOOP_GET_STATUS ignores the 64-bit sizelimit");
	}
	check(!file_open(NULL,&second,name,FILE_RW),
		"open a second loop owner before CLR_FD");
	check(!file_ioctl(loop,LOOP_CLR_FD,0,NULL,&result),
		"LOOP_CLR_FD marks autoclear with multiple openers");
	check(!file_ioctl(second,LOOP_GET_STATUS64,address,mm,&result),
		"CLR_FD keeps status available to another opener");
	check(!file_open(NULL,&third_open,name,FILE_RW),
		"CLR_FD keeps new opens available with another opener");
	file_close(loop),loop=NULL;
	file_close(third_open),third_open=NULL;
	check(!file_ioctl(second,LOOP_CLR_FD,0,NULL,&result),
		"CLR_FD enters rundown for the last remaining opener");
	check(file_ioctl(second,LOOP_GET_STATUS64,address,mm,&result)==ENXIO,
		"rundown rejects status reads for the last opener");
	check(file_open(NULL,&unbound,name,FILE_RW)==ENXIO,
		"rundown rejects a new loop opener");
	file_close(second),second=NULL;
	selftest_wait_while(!loop_backing_info(name+5,&backing_info)&&
		backing_info.configured)task_msleep(1);
	check(file_open(NULL,&unbound,sysfs_path,FILE_READ)==ENOENT,
		"detached loop removes loop sysfs attributes");
	if(unbound){file_close(unbound);unbound=NULL;}
	check(!file_open(NULL,&unbound,name,FILE_RW)&&
		file_ioctl(unbound,LOOP_SET_CAPACITY,0,NULL,&result)==ENXIO,
		"LOOP_SET_CAPACITY reports ENXIO for an unbound loop");
	if(unbound){file_close(unbound);unbound=NULL;}
	check(!loop_ctl_remove_retry(control,(unsigned)number,&result),
		"LOOP_CTL_REMOVE unregisters an unbound loop");
	r=file_ioctl(control,LOOP_CTL_ADD,0xffffffffULL,NULL,&result);
	check(!r&&(result>=0&&result<LOOP_LIMIT),
		"LOOP_CTL_ADD accepts the 32-bit -1 spelling");
	if(!r){
		added=(int)result;
		check(!loop_ctl_remove_retry(control,(unsigned)added,&result),
			"the 32-bit -1 loop index can be removed");
	}
	r=file_ioctl(control,LOOP_CTL_ADD,(uint64_t)(int64_t)-2,NULL,&result);
	check(!r&&(result>=0&&result<LOOP_LIMIT),
		"LOOP_CTL_ADD accepts every negative auto-allocation argument");
	if(!r)check(!loop_ctl_remove_retry(control,(unsigned)result,&result),
		"the negative auto-allocation index can be removed");
	r=file_ioctl(control,LOOP_CTL_ADD,0x100000000ULL,NULL,&result);
	check(!r&&result==0,"LOOP_CTL_ADD truncates the ioctl argument to int");
	if(!r)check(!loop_ctl_remove_retry(control,(unsigned)result,&result),
		"the truncated loop index can be removed");
	r=file_ioctl(control,LOOP_CTL_ADD,UINT64_MAX,NULL,&result);
	check(!r&&(result>=0&&result<LOOP_LIMIT),
		"LOOP_CTL_ADD(-1) creates a new loop index");
	if(!r){
		added=(int)result;
		check(!loop_ctl_remove_retry(control,(unsigned)added,&result),
			"the index returned by LOOP_CTL_ADD can be removed");
	}
out:
	if(change_loop){
		(void)file_ioctl(change_loop,LOOP_CLR_FD,0,NULL,&result);
		file_close(change_loop);
		change_loop=NULL;
	}
	if(change_number>=0){
		selftest_wait_while(!loop_backing_info(change_name+5,&backing_info)&&
			backing_info.configured)task_msleep(1);
		if(control)(void)loop_ctl_remove_retry(control,
			(unsigned)change_number,&result);
	}
	if(collision_registered)(void)sysfs_unregister_attribute(&collision);
	if(loop)file_close(loop);
	if(third_open)file_close(third_open);
	if(second)file_close(second);
	if(unbound)file_close(unbound);
	if(backing_fd>=0)fd_close(backing_fd);
	if(change_fd>=0)fd_close(change_fd);
	if(odd_fd>=0)fd_close(odd_fd);
	if(wrong_fd>=0)fd_close(wrong_fd);
	if(control_fd>=0)fd_close(control_fd);
	if(change_backing)file_close(change_backing);
	if(change_odd){(void)file_remove(change_odd);file_close(change_odd);}
	if(change_wrong)file_close(change_wrong);
	if(mm)mm_unref(mm);
	if(control)file_close(control);
	free(direct_buffer);
	if(own_files){
		fdtable_unref(current->files);
		current->files=saved_files;
	}
}

static void loop_test_log_block_lifetime(const char*object_path,const char*stage){
	gendisk*disk;
	const char*name;
	unsigned openers,in_flight,probe_users;
	if(!object_path||!(name=strrchr(object_path,'/'))||!name[1])return;
	disk=blk_disk_get_by_name(name+1);
	if(!disk)return;
	spinlock_lock(&disk->lifetime_lock);
	openers=disk->openers;
	in_flight=disk->in_flight;
	probe_users=disk->probe_users;
	spinlock_unlock(&disk->lifetime_lock);
	if(openers)openers--;
	log_info("%s: loop lifetime openers=%u in_flight=%u probes=%u",
		stage,openers,in_flight,probe_users);
	blk_disk_put(disk);
}

static int loop_object_detach(const char*name,int64_t instance){
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r;
	r=loop_object_request(&w,instance,0,0,0,0,false,false,false);
	if(!r)r=loop_object_finish(&w,&data,&len);
	if(!r)r=loop_object_call(name,"Detach",data,len,NULL,0,&len);
	return r;
}

static int loop_detach_retry(const char*name){
	int r=ENODEV;
	for(unsigned retry=0;retry<500;retry++){
		r=loop_detach(name);
		if(r!=EBUSY)break;
		task_msleep(1);
	}
	return r;
}

static void loop_stop_probe(const char*name){
	gendisk*disk=blk_disk_get_by_name(name);
	if(!disk)return;
	blk_disk_probe_stop(disk);
	blk_disk_put(disk);
}

static int loop_object_detach_retry(const char*name,int64_t instance){
	int r=ENODEV;
	for(unsigned retry=0;retry<500;retry++){
		r=loop_object_detach(name,instance);
		if(r==ESTALE){
			ipcbus_view value;
			if(!loop_object_get(name,"Instance",&value)&&
				ipcbus_view_int(value,&instance))
				continue;
		}
		if(r!=EBUSY)break;
		task_msleep(1);
	}
	return r;
}

static int loop_object_create_loop(file*backing,char*out_path,size_t out_size,
	int64_t*out_instance){
	file*files[]={backing};
	ipcbus_writer w;
	const void*data;
	const char*created;
	size_t len;
	int r;
	if(!backing||!out_path||!out_size||!out_instance)return EINVAL;
	r=loop_object_request(&w,0,LOOP_REQ_BACKING|LOOP_REQ_RO|LOOP_REQ_AC,
		0,0,0,true,false,false);
	if(!r)r=loop_object_finish(&w,&data,&len);
	if(!r)r=loop_object_call(loop_object_root,"Create",data,len,files,1,&len);
	if(r)return r;
	created=ipcbus_view_string(ipcbus_view_get(ipcbus_view_root(reply,len,NULL),"path"),NULL);
	if(!created||strlcpy(out_path,created,out_size)>=out_size)return ENAMETOOLONG;
	if(!ipcbus_view_int(ipcbus_view_get(ipcbus_view_root(reply,len,NULL),
		"instance"),out_instance))return EBADMSG;
	return 0;
}

static int loop_object_set_flags(const char*path,int64_t instance,
	bool autoclear,bool direct_io){
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r=loop_object_request(&w,instance,LOOP_REQ_AC|LOOP_REQ_DIO,
		0,0,0,false,autoclear,direct_io);
	if(!r)r=loop_object_finish(&w,&data,&len);
	if(!r)r=loop_object_call(path,"SetFlags",data,len,NULL,0,&len);
	return r;
}

static void loop_backing_release_detach_test(file*backing){
	char parent_path[64]={0},parent_device[64]={0};
	char child_name[FILE_NAME_MAX]={0},child_path[64]={0};
	int64_t parent_instance=0;
	file*parent_file=NULL;
	struct loop_device_config config={0};
	int r;
	if(!backing)return;
	r=loop_object_create_loop(backing,parent_path,sizeof(parent_path),
		&parent_instance);
	check(!r,"create a loop-backed source for the private guard release test");
	if(r)goto out;
	r=loop_object_set_flags(parent_path,parent_instance,false,false);
	check(!r,"disable parent autoclear for deterministic nested loop cleanup");
	if(r)goto out;
	if(snprintf(parent_device,sizeof(parent_device),"/dev/%s",
		parent_path+strlen(loop_object_root)+1)>=(int)sizeof(parent_device)){
		check(false,"name the loop-backed private source");
		goto out;
	}
	r=file_open(NULL,&parent_file,parent_device,FILE_READ);
	check(!r&&parent_file,"open the loop-backed private source");
	if(r)goto out;
	config.backing=parent_file;
	config.read_only=true;
	r=loop_configure(&config,child_name,sizeof(child_name));
	check(!r&&child_name[0],
		"loop_configure without a slot configures a nested loop backing");
	if(r)goto out;
	if(snprintf(child_path,sizeof(child_path),"%s/%s",loop_object_root,
		child_name)>=(int)sizeof(child_path)){
		check(false,"name the direct-configured private loop");
		goto out;
	}
	check(loop_object_configured(child_path),
		"direct loop_configure publishes its nested loop leaf");
	/* The child now owns the only reference to the parent loop block file. */
	file_unref(parent_file),parent_file=NULL;
	loop_stop_probe(child_name);
	loop_stop_probe(parent_path+strlen(loop_object_root)+1);
	r=loop_detach(child_name);
	check(!r,"detach releases the final backing reference outside loop_lock");
	if(!r){
		r=loop_detach(parent_path+strlen(loop_object_root)+1);
		check(!r,"final backing unref closes the loop-backed source file");
	}
	check(!loop_object_configured(parent_path),
		"the loop-backed source detaches after its final guard unref");
out:
	if(parent_file)file_unref(parent_file);
	if(child_name[0]){
		loop_stop_probe(child_name);
		for(unsigned retry=0;retry<500;retry++){
			r=loop_detach(child_name);
			if(!r||r==ENODEV)break;
			if(r!=EBUSY)break;
			task_msleep(1);
		}
	}
	if(parent_path[0]&&loop_object_configured(parent_path)){
		loop_stop_probe(parent_path+strlen(loop_object_root)+1);
		(void)loop_object_detach_retry(parent_path,parent_instance);
	}
}

typedef struct loop_aux_io{
	char path[FILE_PATH_MAX];
	int64_t index;
	completion done;
	int result;
}loop_aux_io;

static int loop_aux_open_worker(void*arg){
	loop_aux_io*aux=arg;
	file*opened=NULL;
	char dev[64];
	snprintf(dev,sizeof(dev),"/dev/%s",aux->path+strlen(loop_object_root)+1);
	aux->result=file_open(NULL,&opened,dev,FILE_READ);
	if(!aux->result&&opened)file_close(opened);
	complete(&aux->done);
	return 0;
}

static int loop_aux_detach_worker(void*arg){
	loop_aux_io*aux=arg;
	aux->result=loop_object_detach_retry(aux->path,aux->index);
	complete(&aux->done);
	return 0;
}

static int loop_aux_read_worker(void*arg){
	loop_aux_io*aux=arg;
	file*fo=NULL;
	char value[128];
	size_t done=0;
	int r=ENOENT;
	for(unsigned tries=0;tries<100&&r;tries++){
		r=file_open(NULL,&fo,aux->path,FILE_READ);
		if(!r){
			done=0;
			r=file_read(fo,value,sizeof(value),&done);
			file_close(fo);
			fo=NULL;
		}
		if(r)task_msleep(1);
	}
	aux->result=r;
	if(fo)file_close(fo);
	complete(&aux->done);
	return 0;
}

static int loop_aux_remove_worker(void*arg){
	loop_aux_io*aux=arg;
	file*control=NULL;
	intn_t result=-1;
	aux->result=file_open(NULL,&control,"/dev/loop-control",FILE_RW);
	if(!aux->result&&control)
		aux->result=file_ioctl(control,LOOP_CTL_REMOVE,
			(uint64_t)aux->index,NULL,&result);
	if(control)file_close(control);
	complete(&aux->done);
	return 0;
}

typedef struct loop_sysfs_rollback_race{
	char reader_path[FILE_PATH_MAX];
	char publish_path[FILE_PATH_MAX];
	char collision_path[FILE_PATH_MAX];
	char disk_name[FILE_NAME_MAX];
	unsigned index,holds,publish_hits;
	bool reader_started,callback_paused,publish_mismatch_logged;
	file*backing;
	struct loop_device_config config;
	task*reader,*configure_task;
	completion entered,held,release,unregister_started,configure_done,reader_done;
	completion callback_entered,continue_read,publish_entered,publish_continue;
	int reader_result,configure_result;
	size_t reader_bytes;
	int publish_wait_result;
}loop_sysfs_rollback_race;

static void loop_sysfs_rollback_hold(void*arg){
	loop_sysfs_rollback_race*race=arg;
	__atomic_add_fetch(&race->holds,1,__ATOMIC_RELAXED);
	complete(&race->entered);
}

static void loop_sysfs_rollback_reader_callback(gendisk*disk,void*arg){
	loop_sysfs_rollback_race*race=arg;
	if(!disk||strcmp(disk->name,race->disk_name))return;
	if(__atomic_exchange_n(&race->callback_paused,true,__ATOMIC_ACQ_REL))return;
	complete(&race->callback_entered);
	(void)wait_for_completion(&race->continue_read);
}

static void loop_sysfs_rollback_unregister(const char*path,void*arg){
	loop_sysfs_rollback_race*race=arg;
	if(task_current()!=race->configure_task)return;
	if(strcmp(path,race->publish_path))return;
	complete(&race->unregister_started);
}

static int loop_sysfs_rollback_reader(void*arg){
	loop_sysfs_rollback_race*race=arg;
	file*fo=NULL;
	char value[128];
	size_t done=0;
	int r=ENOENT;
	for(unsigned tries=0;tries<500&&r;tries++){
		r=file_open(NULL,&fo,race->reader_path,FILE_READ);
		if(r)task_msleep(1);
	}
	if(!r){
		(void)wait_for_completion(&race->release);
		r=file_read(fo,value,sizeof(value),&done);
		file_close(fo);
	}
	race->reader_result=r;
	race->reader_bytes=done;
	complete(&race->reader_done);
	return 0;
}

static void loop_sysfs_rollback_publish(const char*path,void*arg){
	loop_sysfs_rollback_race*race=arg;
	if(task_current()!=race->configure_task)return;
	if(strcmp(path,race->publish_path)&&strcmp(path,race->collision_path)){
		if(!race->publish_mismatch_logged){
			race->publish_mismatch_logged=true;
			log_error("loop rollback ignored sysfs publish %s expected %s",
				path,race->publish_path);
		}
		return;
	}
	if(race->publish_hits++)return;
	complete(&race->publish_entered);
	(void)wait_for_completion(&race->publish_continue);
}

static int loop_sysfs_rollback_configure(void*arg){
	loop_sysfs_rollback_race*race=arg;
	race->configure_result=loop_configure_slot(race->index,&race->config,NULL,0);
	complete(&race->configure_done);
	return 0;
}

static __attribute__((noinline)) void loop_sysfs_rollback_test(
	file*backing,file*control
){
	static loop_sysfs_rollback_race race;
	static sysfs_attribute collision;
	static char collision_path[FILE_PATH_MAX];
	task*configure=NULL;
	task*aux_task=NULL;
	gendisk*disk;
	bool configure_started=false,reader_opened=false,collision_registered=false;
	bool callback_active=false;
	bool aux_started=false,aux_filter_ok=true;
	loop_aux_io aux_read={0};
	intn_t result=-1;
	int code,r,other_index=-1;
	char loop_path[64];
	char other_name[32],other_path[FILE_PATH_MAX];
	if(!backing||!control)return;
	memzero(&race,sizeof(race));
	memzero(&collision,sizeof(collision));
	completion_init(&race.entered,"loop-sysfs-rollback-entered");
	completion_init(&race.held,"loop-sysfs-rollback-held");
	completion_init(&race.release,"loop-sysfs-rollback-release");
	completion_init(&race.unregister_started,"loop-sysfs-rollback-unregister");
	completion_init(&race.configure_done,"loop-sysfs-rollback-configure");
	completion_init(&race.reader_done,"loop-sysfs-rollback-reader-done");
	completion_init(&race.callback_entered,"loop-sysfs-rollback-callback-entered");
	completion_init(&race.continue_read,"loop-sysfs-rollback-continue-read");
	completion_init(&race.publish_entered,"loop-sysfs-rollback-publish-entered");
	completion_init(&race.publish_continue,"loop-sysfs-rollback-publish-continue");
	r=file_ioctl(control,LOOP_CTL_GET_FREE,0,NULL,&result);
	check(!r&&result>=0&&result<LOOP_LIMIT,
		"allocate a loop for the sysfs rollback deadlock test");
	if(r||result<0||result>=LOOP_LIMIT)return;
	race.index=(unsigned)result;
	snprintf(race.disk_name,sizeof(race.disk_name),"loop%u",race.index);
	disk=blk_disk_get_by_name(race.disk_name);
	check(disk!=NULL,"pin the loop disk before the sysfs rollback test");
	if(!disk)return;
	blk_disk_probe_stop(disk);
	blk_disk_put(disk);
	snprintf(loop_path,sizeof(loop_path),"/sys/block/loop%u/loop/backing_file",
		race.index);
	strlcpy(race.reader_path,loop_path,sizeof(race.reader_path));
	snprintf(race.collision_path,sizeof(race.collision_path),
		"/block/loop%u/loop/offset",race.index);
	/* Let backing_file publish and hold its reader before the later
	 * offset collision blocks rollback publication. */
	strlcpy(race.publish_path,race.collision_path,sizeof(race.publish_path));
	strlcpy(collision_path,race.collision_path,sizeof(collision_path));
	collision=(sysfs_attribute){
		.path=collision_path,.mode=0444,.read=loop_test_empty_sysfs_read};
	r=sysfs_register_attribute(&collision);
	if(r)log_error("later loop sysfs collision registration returned %d for %s",
		r,collision_path);
	check(!r,"reserve a later loop sysfs attribute for rollback");
	if(r)return;
	/* Release this collision only after successful registration. */
	collision_registered=true;
	r=file_ioctl(control,LOOP_CTL_ADD,UINT64_MAX,NULL,&result);
	check(!r&&result>=0&&result<LOOP_LIMIT,
		"add an unrelated loop for the sysfs read hook filter");
	if(!r&&result>=0&&result<LOOP_LIMIT){
		other_index=(int)result;
		snprintf(other_name,sizeof(other_name),"loop%d",other_index);
		snprintf(other_path,sizeof(other_path),
			"/sys/block/loop%d/loop/backing_file",other_index);
		struct loop_device_config other_config={
			.backing=backing,.read_only=true};
		r=loop_configure_slot((unsigned)other_index,&other_config,NULL,0);
		check(!r,"configure the unrelated loop for the sysfs read hook filter");
		if(r)aux_filter_ok=false;
	}else aux_filter_ok=false;
	race.backing=backing;
	race.config=(struct loop_device_config){
		.backing=backing,.read_only=true};
	loop_set_sysfs_read_test_hook(loop_sysfs_rollback_reader_callback,&race);
	if(aux_filter_ok){
		strlcpy(aux_read.path,other_path,sizeof(aux_read.path));
		completion_init(&aux_read.done,"loop-rollback-aux-read");
		aux_task=task_create_kernel_ex("loop-rollback-filter-read",
			loop_aux_read_worker,&aux_read,TASK_PRIORITY_DEFAULT,false);
		aux_started=aux_task&&!task_start(aux_task);
		check(aux_started,"start an unrelated loop sysfs read in the hook window");
		if(aux_started){
			r=wait_for_completion_timeout(&aux_read.done,1000);
			check(!r,"the sysfs read hook filter allows unrelated loop reads");
			if(r){
				complete(&race.continue_read);
				(void)task_join(aux_task,NULL);
				aux_task=NULL;
				aux_filter_ok=false;
			}else{
				check(!task_join(aux_task,&code)&&!code&&!aux_read.result,
					"the unrelated loop sysfs read completes cleanly");
				aux_task=NULL;
			}
		}else if(aux_task){
			task_free(aux_task);
			aux_task=NULL;
			aux_filter_ok=false;
		}
	}
	if(aux_filter_ok){
		sysfs_attribute_set_hold_test_hook(loop_sysfs_rollback_hold,&race);
		sysfs_attribute_set_unregister_test_hook(loop_sysfs_rollback_unregister,&race);
		sysfs_attribute_set_publish_test_hook(loop_sysfs_rollback_publish,&race);
		race.reader=task_create_kernel_ex("loop-sysfs-rollback-reader",
			loop_sysfs_rollback_reader,&race,TASK_PRIORITY_DEFAULT,false);
		race.reader_started=race.reader&&!task_start(race.reader);
		check(race.reader_started,"start the sysfs rollback reader");
		configure=task_create_kernel_ex("loop-sysfs-rollback-configure",
			loop_sysfs_rollback_configure,&race,TASK_PRIORITY_DEFAULT,false);
		race.configure_task=configure;
		configure_started=configure&&!task_start(configure);
		check(configure_started,
			"start the sysfs rollback configure worker");
		if(configure_started&&race.reader_started){
			for(unsigned step=0;step<32&&!reader_opened;step++){
				r=wait_for_completion_timeout(&race.publish_entered,2500);
				if(r)break;
				complete(&race.publish_continue);
				reader_opened=!wait_for_completion_timeout(&race.entered,100);
			}
			check(reader_opened,
				"sysfs reader enters an active attribute during publication");
			if(reader_opened){
				complete(&race.release);
				r=wait_for_completion_timeout(&race.callback_entered,2500);
				callback_active=!r;
				if(callback_active)
					check(!r,"sysfs reader enters its callback before rollback completes");
				complete(&race.publish_continue);
				if(callback_active){
					r=wait_for_completion_timeout(&race.unregister_started,2500);
					check(!r,"rollback unregister starts while the reader is active");
				}
				complete(&race.continue_read);
				r=wait_for_completion_timeout(&race.configure_done,3000);
				if(r)log_error("loop rollback configure still blocked after publish: result=%d",
					race.configure_result);
				check(!r,"sysfs rollback completes while its active reader drains");
				if(!r)check(race.configure_result==EEXIST,
					"sysfs rollback reports the later attribute collision");
			}
		}
	}
	complete(&race.release);
	complete(&race.publish_continue);
	complete(&race.continue_read);
	if(race.reader){
		if(race.reader_started){
			r=wait_for_completion_timeout(&race.reader_done,1000);
			check(!r,"sysfs rollback reader leaves its active callback");
			if(!r)check(race.reader_result!=0||!race.reader_bytes,
				"reader sees an unpublished configuring loop as unavailable");
			check(!task_join(race.reader,&code)&&!code,
				"join the sysfs rollback reader");
		}else task_free(race.reader);
		race.reader=NULL;
	}
	if(configure){
		if(configure_started)check(!task_join(configure,&code)&&!code,
			"join the sysfs rollback configure worker");
		else task_free(configure);
		configure=NULL;
	}
	sysfs_attribute_set_publish_test_hook(NULL,NULL);
	sysfs_attribute_set_hold_test_hook(NULL,NULL);
	sysfs_attribute_set_unregister_test_hook(NULL,NULL);
	loop_set_sysfs_read_test_hook(NULL,NULL);
	if(collision_registered)check(!sysfs_unregister_attribute(&collision),
		"release the later sysfs collision after rollback");
	for(unsigned tries=0;tries<100&&r==EBUSY;tries++){
		task_msleep(1);
		r=file_ioctl(control,LOOP_CTL_REMOVE,(uint64_t)race.index,NULL,&result);
	}
	if(r&&r!=ENODEV)
		log_warn("sysfs rollback cleanup remove returned %s",strerror(r));
	if(other_index>=0){
		(void)loop_detach_retry(other_name);
		(void)file_ioctl(control,LOOP_CTL_REMOVE,(uint64_t)other_index,NULL,&result);
	}
}

typedef struct loop_sysfs_remove_race{
	char object[64];
	char reader_path[FILE_PATH_MAX];
	int64_t instance;
	completion done;
	completion entered;
	completion overlap;
	completion held;
	completion unregister_started;
	completion release_read;
	unsigned errors;
	unsigned successes;
	int detach_result;
	bool hold_paused;
}loop_sysfs_remove_race;

static void loop_sysfs_remove_hold(void*arg){
	loop_sysfs_remove_race*race=arg;
	if(__atomic_exchange_n(&race->hold_paused,true,__ATOMIC_ACQ_REL))return;
	complete(&race->held);
	(void)wait_for_completion(&race->release_read);
}

static void loop_sysfs_remove_unregister(const char*path,void*arg){
	loop_sysfs_remove_race*race=arg;
	(void)path;
	complete(&race->unregister_started);
}

static int loop_sysfs_remove_detacher(void*arg){
	loop_sysfs_remove_race*race=arg;
	race->detach_result=loop_object_detach_retry(race->object,race->instance);
	return 0;
}

static int loop_sysfs_remove_reader(void*arg){
	loop_sysfs_remove_race*race=arg;
	file*fo=NULL;char value[128];size_t done=0;
	int r=ENOENT;
	for(unsigned tries=0;tries<100&&r;tries++){
		r=file_open(NULL,&fo,race->reader_path,FILE_READ);
		if(!r){
			r=file_read(fo,value,sizeof(value),&done);
			file_close(fo);
			fo=NULL;
		}
		if(r)task_msleep(1);
	}
	if(!r)race->successes++;
	else race->errors++;
	complete(&race->entered);
	(void)wait_for_completion(&race->overlap);
	fo=NULL,done=0;
	r=file_open(NULL,&fo,race->reader_path,FILE_READ);
	if(!r){
		r=file_read(fo,value,sizeof(value),&done);
		if(!r)race->successes++;
		file_close(fo);
	}
	if(r&&r!=ENOENT&&r!=ENODEV&&r!=ENXIO)race->errors++;
	complete(&race->done);
	return 0;
}

static __attribute__((noinline)) void loop_sysfs_remove_race_test(file*backing){
	static loop_sysfs_remove_race race;
	file*control=NULL,*loop=NULL,*files[]={backing};
	task*reader=NULL,*detacher=NULL;ipcbus_writer w;const void*data;const char*created;
	size_t len;int64_t instance=0;intn_t result;int code,r,index=-1;
	char dev[64];
	bool reader_started=false,detacher_started=false;
	created=NULL;
	memzero(&race,sizeof(race));
	completion_init(&race.done,"loop-sysfs-remove-done");
	completion_init(&race.entered,"loop-sysfs-remove-entered");
	completion_init(&race.overlap,"loop-sysfs-remove-overlap");
	completion_init(&race.held,"loop-sysfs-remove-held");
	completion_init(&race.unregister_started,"loop-sysfs-remove-unregister");
	completion_init(&race.release_read,"loop-sysfs-remove-release-read");
	r=file_open(NULL,&control,"/dev/loop-control",FILE_RW);
	if(!check(!r,"open loop-control for the sysfs removal race")||r)goto out;
	r=loop_object_request(&w,0,LOOP_REQ_BACKING|LOOP_REQ_RO|LOOP_REQ_AC,
		0,0,0,true,false,false);
	if(!r)r=loop_object_finish(&w,&data,&len);
	if(!r)r=loop_object_call(loop_object_root,"Create",data,len,files,1,&len);
	if(!check(!r,"create a loop for concurrent sysfs removal")||r)goto out;
	created=ipcbus_view_string(ipcbus_view_get(ipcbus_view_root(reply,len,NULL),"path"),NULL);
	if(!check(created&&ipcbus_view_int(ipcbus_view_get(ipcbus_view_root(reply,len,NULL),
		"instance"),&instance),"the sysfs removal race loop has a path and instance"))
		goto out;
	if(strlcpy(race.object,created,sizeof(race.object))>=sizeof(race.object))goto out;
	{
		ipcbus_view view;
		bool autoclear=true;
		check(!loop_object_get(created,"Backing",&view)&&
			ipcbus_view_bool(ipcbus_view_get(view,"autoclear"),&autoclear)&&!autoclear,
			"the sysfs removal race loop disables autoclear");
	}
	race.instance=instance;
	index=(int)strtoull(created+strlen(loop_object_root)+5,NULL,10);
	snprintf(dev,sizeof(dev),"/dev/loop%d",index);
	if(!check(!file_open(NULL,&loop,dev,FILE_READ),
		"open the read-only loop for the sysfs removal race"))goto out;
	snprintf(race.reader_path,sizeof(race.reader_path),
		"/sys/block/loop%d/loop/backing_file",index);
	reader=task_create_kernel_ex("loop-sysfs-remove-reader",loop_sysfs_remove_reader,
		&race,TASK_PRIORITY_DEFAULT,false);
	reader_started=reader&&!task_start(reader);
	check(reader_started,"start concurrent sysfs reader");
	r=reader_started?wait_for_completion_timeout(&race.entered,1000):ETIMEDOUT;
	check(!r&&race.successes,"sysfs reader completes a successful read before removal");
	if(r||!race.successes)goto out;
	sysfs_attribute_set_hold_test_hook(loop_sysfs_remove_hold,&race);
	sysfs_attribute_set_unregister_test_hook(loop_sysfs_remove_unregister,&race);
	complete(&race.overlap);
	r=wait_for_completion_timeout(&race.held,1000);
	check(!r,"sysfs reader holds an active callback for removal");
	if(r)goto out;
	file_close(loop),loop=NULL;
	detacher=task_create_kernel_ex("loop-sysfs-remove-detacher",
		loop_sysfs_remove_detacher,&race,TASK_PRIORITY_DEFAULT,false);
	detacher_started=detacher&&!task_start(detacher);
	check(detacher_started,"start concurrent loop removal");
	r=detacher_started?wait_for_completion_timeout(&race.unregister_started,1000):ETIMEDOUT;
	check(!r,"loop removal reaches sysfs unregister while reader is active");
	if(r)goto out;
	complete(&race.release_read);
	sysfs_attribute_set_hold_test_hook(NULL,NULL);
	sysfs_attribute_set_unregister_test_hook(NULL,NULL);
	selftest_wait_while(loop_object_configured(created))task_msleep(1);
	r=loop_ctl_remove_retry(control,(unsigned)index,&result);
	check(!r,"remove loop after sysfs reader race");
	if(!r)index=-1;
	if(reader){
		if(reader_started){
			int jr;
			r=wait_for_completion_timeout(&race.done,1000);
			check(!r,"sysfs reader terminates");
			if(r){
				complete(&race.overlap);
				complete(&race.release_read);
			}
			jr=task_join(reader,&code);
			check(!r&&!jr&&!code&&!race.errors&&race.successes,
				"sysfs reader race has a successful read and no errors");
		}else task_free(reader);
		reader=NULL;
	}
	if(detacher){
		if(detacher_started)check(!task_join(detacher,&code)&&!code&&race.detach_result==0,
			"loop removal completes after the active reader is released");
		else task_free(detacher);
		detacher=NULL;
	}
out:
	complete(&race.release_read);
	sysfs_attribute_set_hold_test_hook(NULL,NULL);
	sysfs_attribute_set_unregister_test_hook(NULL,NULL);
	if(reader){
		if(reader_started){
			complete(&race.overlap);
			complete(&race.done);
			(void)task_join(reader,NULL);
		}else task_free(reader);
		reader=NULL;
	}
	if(detacher){
		if(detacher_started)(void)task_join(detacher,NULL);
		else task_free(detacher);
		detacher=NULL;
	}
	if(loop){
		(void)file_ioctl(loop,LOOP_CLR_FD,0,NULL,&result);
		file_close(loop),loop=NULL;
	}
	if(created&&loop_object_configured(created))
		(void)loop_object_detach_retry(created,instance);
	selftest_wait_while(created&&loop_object_configured(created))task_msleep(1);
	if(control&&index>=0)(void)loop_ctl_remove_retry(control,
		(unsigned)index,&result);
	if(loop)file_close(loop);
	if(control)file_close(control);
}

typedef struct loop_open_detach_race{
	char path[64];
	char disk_name[FILE_NAME_MAX];
	int64_t instance;
	completion open_checked;
	completion release_open;
	completion opened;
	completion release_opened;
	completion detach_started;
	completion release_detach;
	file*opened_file;
	int open_result;
	int detach_result;
}loop_open_detach_race;

static int loop_open_worker(void*arg){
	loop_open_detach_race*race=arg;
	char dev[64];
	log_debug("loop open worker pid=%d race=%p",task_current()?task_current()->pid:-1,
		(void*)race);
	snprintf(dev,sizeof(dev),"/dev/%s",
		race->path+strlen(loop_object_root)+1);
	race->open_result=file_open(NULL,&race->opened_file,dev,FILE_READ);
	complete(&race->opened);
	(void)wait_for_completion(&race->release_opened);
	if(race->opened_file){
		file_close(race->opened_file);
		race->opened_file=NULL;
	}
	return 0;
}

static int loop_open_detach_worker(void*arg){
	loop_open_detach_race*race=arg;
	log_debug("loop detach worker pid=%d race=%p",task_current()?task_current()->pid:-1,
		(void*)race);
	race->detach_result=loop_object_detach(race->path,race->instance);
	return 0;
}

static void loop_open_window_hook(gendisk*disk,void*arg){
	loop_open_detach_race*race=arg;
	if(!disk||strcmp(disk->name,race->disk_name))return;
	log_debug("loop open hook pid=%d release_open=%p",task_current()?task_current()->pid:-1,
		(void*)&race->release_open);
	complete(&race->open_checked);
	(void)wait_for_completion(&race->release_open);
}

static void loop_open_detach_window_hook(gendisk*disk,void*arg){
	loop_open_detach_race*race=arg;
	if(!disk||strcmp(disk->name,race->disk_name))return;
	log_debug("loop detach hook pid=%d release_detach=%p",task_current()?task_current()->pid:-1,
		(void*)&race->release_detach);
	complete(&race->detach_started);
	(void)wait_for_completion(&race->release_detach);
}

static __attribute__((noinline)) void loop_open_detach_test(file*backing){
	static loop_open_detach_race race;
	static char aux_path[64];
	static int64_t aux_instance;
	memzero(&race,sizeof(race));
	file*files[]={backing};
	task*opener=NULL,*detach=NULL,*aux_task=NULL;
	bool opener_started=false,detach_started=false;
	bool aux_ready=false,aux_started=false;
	bool release_open_sent=false,release_opened_sent=false;
	bool release_detach_sent=false;
	bool sync_ready=false;
	loop_aux_io aux_open={0},aux_detach={0};
	ipcbus_writer w;
	ipcbus_view view;
	const void*data;
	const char*created;
	size_t len;
	int64_t instance;
	bool autoclear=true;
	int code;
	int r;
	if(!backing)return;
	r=loop_object_request(&w,0,LOOP_REQ_BACKING|LOOP_REQ_RO|LOOP_REQ_AC,
		0,0,0,true,false,false);
	if(!r)r=loop_object_finish(&w,&data,&len);
	if(!r)r=loop_object_call(loop_object_root,"Create",data,len,files,1,&len);
	if(!check(!r,"create a loop for the atomic open reservation test")||r)return;
	created=ipcbus_view_string(ipcbus_view_get(
		ipcbus_view_root(reply,len,NULL),"path"),NULL);
	if(!created||strlcpy(race.path,created,sizeof(race.path))>=sizeof(race.path)||
		!ipcbus_view_int(ipcbus_view_get(ipcbus_view_root(reply,len,NULL),
		"instance"),&instance))goto out;
	strlcpy(race.disk_name,race.path+strlen(loop_object_root)+1,
		sizeof(race.disk_name));
	race.instance=instance;
	check(!loop_object_get(race.path,"Backing",&view)&&
		ipcbus_view_bool(ipcbus_view_get(view,"autoclear"),&autoclear)&&!autoclear,
		"the open/detach race loop disables autoclear");
	aux_path[0]=0;
	aux_instance=0;
	r=loop_object_create_loop(backing,aux_path,sizeof(aux_path),&aux_instance);
	aux_ready=!r;
	check(!r,"create an unrelated loop for the open/detach hook filter");
	completion_init(&race.open_checked,"loop-open-checked");
	completion_init(&race.release_open,"loop-open-release");
	completion_init(&race.opened,"loop-open-opened");
	completion_init(&race.release_opened,"loop-open-release-opened");
	completion_init(&race.detach_started,"loop-open-detach-started");
	completion_init(&race.release_detach,"loop-open-detach-release");
	sync_ready=true;
	log_debug("loop open/detach race state=%p release_open=%p release_opened=%p release_detach=%p",
		(void*)&race,(void*)&race.release_open,(void*)&race.release_opened,
		(void*)&race.release_detach);
	opener=task_create_kernel_ex("loop-open-race-opener",loop_open_worker,
		&race,TASK_PRIORITY_DEFAULT,false);
	detach=task_create_kernel_ex("loop-open-race-detach",loop_open_detach_worker,
		&race,TASK_PRIORITY_DEFAULT,false);
	loop_set_open_test_hook(loop_open_window_hook,&race);
	loop_set_detach_test_hook(loop_open_detach_window_hook,&race);
	if(aux_ready){
		strlcpy(aux_open.path,aux_path,sizeof(aux_open.path));
		completion_init(&aux_open.done,"loop-open-filter-aux");
		aux_task=task_create_kernel_ex("loop-open-filter-aux",loop_aux_open_worker,
			&aux_open,TASK_PRIORITY_DEFAULT,false);
		aux_started=aux_task&&!task_start(aux_task);
		check(aux_started,"start an unrelated loop open in the open hook window");
		if(aux_started){
			r=wait_for_completion_timeout(&aux_open.done,1000);
			check(!r,"the open hook filter allows unrelated loop opens");
			if(r){
				complete(&race.release_open),release_open_sent=true;
				(void)task_join(aux_task,NULL);
				aux_task=NULL;
				goto release;
			}
			check(!task_join(aux_task,&code)&&!code&&!aux_open.result,
				"the unrelated loop open completes cleanly");
			aux_task=NULL;
		}else if(aux_task){
			task_free(aux_task);
			aux_task=NULL;
			goto release;
		}
	}
	if(aux_ready){
		strlcpy(aux_detach.path,aux_path,sizeof(aux_detach.path));
		aux_detach.index=aux_instance;
		completion_init(&aux_detach.done,"loop-detach-filter-aux");
		aux_task=task_create_kernel_ex("loop-detach-filter-aux",loop_aux_detach_worker,
			&aux_detach,TASK_PRIORITY_DEFAULT,false);
		aux_started=aux_task&&!task_start(aux_task);
		check(aux_started,"start an unrelated loop detach in the detach hook window");
		if(aux_started){
			r=wait_for_completion_timeout(&aux_detach.done,1000);
			check(!r,"the detach hook filter allows unrelated loop detaches");
			if(r){
				complete(&race.release_detach),release_detach_sent=true;
				(void)task_join(aux_task,NULL);
				aux_task=NULL;
				goto release;
			}
			check(!task_join(aux_task,&code)&&!code&&!aux_detach.result,
				"the unrelated loop detach completes cleanly");
			aux_task=NULL;
		}else if(aux_task){
			task_free(aux_task);
			aux_task=NULL;
			goto release;
		}
	}
	if(opener&&!task_start(opener))opener_started=true;
	check(opener_started,"start the loop opener for the atomic reservation test");
	r=opener_started?wait_for_completion_timeout(&race.open_checked,1000):ETIMEDOUT;
	check(!r,"the loop opener reaches its reservation handshake");
	if(r){loop_remove_open_failed=true;goto release;}
	if(detach&&!task_start(detach))detach_started=true;
	check(detach_started,"start the loop detach for the atomic reservation test");
	if(!detach_started)goto release;
	complete(&race.release_open),release_open_sent=true;
	r=wait_for_completion_timeout(&race.opened,1000);
	check(!r,"the opener completes its atomic reservation");
	if(r){loop_remove_open_failed=true;goto release;}
	check(race.open_result==0,"the opener succeeds before detach samples openers");
	complete(&race.release_detach),release_detach_sent=true;
	if(detach){
		check(!task_join(detach,&code)&&!code&&race.detach_result==EBUSY,
			"detach refuses the opener's live reservation");
		detach=NULL;
		detach_started=false;
	}
	complete(&race.release_opened),release_opened_sent=true;
	if(opener){
		check(!task_join(opener,&code)&&!code,"join the raced loop opener");
		opener=NULL;
		opener_started=false;
	}
release:
	if(sync_ready){
		if(!release_open_sent)complete(&race.release_open),release_open_sent=true;
		if(!release_detach_sent)complete(&race.release_detach),release_detach_sent=true;
		if(!release_opened_sent)complete(&race.release_opened),release_opened_sent=true;
	}
	loop_set_open_test_hook(NULL,NULL);
	loop_set_detach_test_hook(NULL,NULL);
	if(opener){
		if(opener_started)check(!task_join(opener,&code)&&!code,
			"join the loop opener cleanup task");
		else task_free(opener);
		opener=NULL;
	}
	if(detach){
		if(detach_started)check(!task_join(detach,&code)&&!code,
			"join the loop detach cleanup task");
		else task_free(detach);
		detach=NULL;
	}
out:
	if(aux_path[0]&&loop_object_configured(aux_path))
		(void)loop_object_detach_retry(aux_path,aux_instance);
	if(loop_object_configured(race.path))
		(void)loop_object_detach_retry(race.path,race.instance);
}
typedef struct loop_open_remove_state_race{
	char path[64];
	char disk_name[FILE_NAME_MAX];
	int index;
	completion open_checked;
	completion release_open;
	completion opened;
	completion release_opened;
	file*opened_file;
	int open_result;
}loop_open_remove_state_race;

static int loop_open_remove_state_worker(void*arg){
	loop_open_remove_state_race*race=arg;
	char dev[64];
	strlcpy(dev,race->path,sizeof(dev));
	race->open_result=file_open(NULL,&race->opened_file,dev,FILE_READ);
	complete(&race->opened);
	(void)wait_for_completion(&race->release_opened);
	if(race->opened_file){
		file_close(race->opened_file);
		race->opened_file=NULL;
	}
	return 0;
}

static void loop_remove_state_hook(gendisk*disk,void*arg){
	loop_open_remove_state_race*race=arg;
	if(!disk||strcmp(disk->name,race->disk_name))return;
	complete(&race->open_checked);
	(void)wait_for_completion(&race->release_open);
}

static __attribute__((noinline)) void loop_open_remove_state_test(file*backing){
	static loop_open_remove_state_race race;
	static char aux_path[64];
	static int64_t aux_instance;
	file*control=NULL;
	task*opener=NULL,*aux_task=NULL;
	bool opener_started=false,release_open_sent=false,release_opened_sent=false;
	bool aux_ready=false,aux_started=false;
	loop_aux_io aux_open={0};
	intn_t result=-1;
	int code,r;
	memzero(&race,sizeof(race));
	race.index=-1;
	r=file_open(NULL,&control,"/dev/loop-control",FILE_RW);
	check(!r,"open loop-control for the removing/open race");
	if(r)goto out;
	aux_path[0]=0;
	aux_instance=0;
	r=loop_object_create_loop(backing,aux_path,sizeof(aux_path),&aux_instance);
	aux_ready=!r;
	check(!r,"create an unrelated loop for the removing/open hook filter");
	r=file_ioctl(control,LOOP_CTL_GET_FREE,0,NULL,&result);
	check(!r&&result>=0&&result<LOOP_LIMIT,
		"allocate an unbound loop for the removing/open race");
	if(r||result<0||result>=LOOP_LIMIT)goto out;
	race.index=(int)result;
	snprintf(race.disk_name,sizeof(race.disk_name),"loop%d",race.index);
	snprintf(race.path,sizeof(race.path),"/dev/loop%d",race.index);
	completion_init(&race.open_checked,"loop-remove-state-open-checked");
	completion_init(&race.release_open,"loop-remove-state-open-release");
	completion_init(&race.opened,"loop-remove-state-opened");
	completion_init(&race.release_opened,"loop-remove-state-open-release-opened");
	opener=task_create_kernel_ex("loop-remove-state-open",loop_open_remove_state_worker,
		&race,TASK_PRIORITY_DEFAULT,false);
	loop_set_open_test_hook(loop_remove_state_hook,&race);
	if(aux_ready){
		strlcpy(aux_open.path,aux_path,sizeof(aux_open.path));
		completion_init(&aux_open.done,"loop-remove-state-filter-aux");
		aux_task=task_create_kernel_ex("loop-remove-state-filter-aux",
			loop_aux_open_worker,&aux_open,TASK_PRIORITY_DEFAULT,false);
		aux_started=aux_task&&!task_start(aux_task);
		check(aux_started,"start an unrelated loop open in the remove-state hook window");
		if(aux_started){
			r=wait_for_completion_timeout(&aux_open.done,1000);
			check(!r,"the remove-state open hook filter allows unrelated opens");
			if(r){
				complete(&race.release_open),release_open_sent=true;
				(void)task_join(aux_task,NULL);
				aux_task=NULL;
				goto release;
			}
			check(!task_join(aux_task,&code)&&!code&&!aux_open.result,
				"the unrelated loop open completes cleanly");
			aux_task=NULL;
		}else if(aux_task){
			task_free(aux_task);
			aux_task=NULL;
			goto release;
		}
	}
	if(opener&&!task_start(opener))opener_started=true;
	check(opener_started,"start the removing/open race opener");
	r=opener_started?wait_for_completion_timeout(&race.open_checked,1000):ETIMEDOUT;
	check(!r,"the removing/open race reaches its open handshake");
	if(r)goto release;
	complete(&race.release_open),release_open_sent=true;
	r=wait_for_completion_timeout(&race.opened,1000);
	check(!r,"the removing/open race opener completes");
	if(r){loop_remove_open_failed=true;goto release;}
	check(!race.open_result,"the opener owns the loop before control removal");
	check(file_ioctl(control,LOOP_CTL_REMOVE,(uint64_t)race.index,NULL,&result)==EBUSY,
		"LOOP_CTL_REMOVE refuses an open loop");
	complete(&race.release_opened),release_opened_sent=true;
	check(!task_join(opener,&code)&&!code,"join the removing/open race opener");
	opener=NULL;
	opener_started=false;
	r=loop_ctl_remove_retry(control,(unsigned)race.index,&result);
	check(!r,"LOOP_CTL_REMOVE unregisters the raced loop");
	if(!r)race.index=-1;
release:
	if(!release_open_sent)complete(&race.release_open),release_open_sent=true;
	if(!release_opened_sent)complete(&race.release_opened),release_opened_sent=true;
	loop_set_open_test_hook(NULL,NULL);
	if(opener){
		if(opener_started)check(!task_join(opener,&code)&&!code,
			"join the removing/open cleanup task");
		else task_free(opener);
		opener=NULL;
	}
out:
	if(aux_path[0]&&loop_object_configured(aux_path))
		(void)loop_object_detach_retry(aux_path,aux_instance);
	if(control&&race.index>=0)
		(void)loop_ctl_remove_retry(control,(unsigned)race.index,&result);
	if(control)file_close(control);
}

typedef struct loop_control_remove_configure_race{
	char path[64];
	int index;
	completion remove_started;
	completion release_remove;
	completion done;
	int remove_result;
	int configure_result;
}loop_control_remove_configure_race;

static void loop_control_remove_hook(gendisk*disk,void*arg){
	loop_control_remove_configure_race*race=arg;
	if(!disk||strcmp(disk->name,race->path))return;
	complete(&race->remove_started);
	(void)wait_for_completion(&race->release_remove);
}

static int loop_control_remove_worker(void*arg){
	loop_control_remove_configure_race*race=arg;
	file*control=NULL;
	intn_t result=-1;
	race->remove_result=file_open(NULL,&control,"/dev/loop-control",FILE_RW);
	if(!race->remove_result)
		race->remove_result=file_ioctl(control,LOOP_CTL_REMOVE,
		(uint64_t)race->index,NULL,&result);
	if(control)file_close(control);
	complete(&race->done);
	return 0;
}

static __attribute__((noinline)) void loop_control_remove_configure_test(file*backing){
	static loop_control_remove_configure_race race;
	file*control=NULL;
	task*remover=NULL,*aux_task=NULL;
	bool remover_started=false,release_sent=false;
	bool aux_started=false;
	loop_aux_io aux_remove={0};
	intn_t result;
	struct loop_device_config config={.backing=backing,.read_only=true};
	int code,r,other_index=-1;
	if(!backing)return;
	memzero(&race,sizeof(race));
	race.index=-1;
	completion_init(&race.remove_started,"loop-control-remove-started");
	completion_init(&race.release_remove,"loop-control-remove-release");
	completion_init(&race.done,"loop-control-remove-done");
	r=file_open(NULL,&control,"/dev/loop-control",FILE_RW);
	check(!r,"open loop-control for the remove/configure race");
	if(r)goto out;
	r=file_ioctl(control,LOOP_CTL_GET_FREE,0,NULL,&result);
	check(!r&&result>=0&&result<LOOP_LIMIT,
		"allocate an unbound loop for the remove/configure race");
	if(r||result<0||result>=LOOP_LIMIT)goto out;
	race.index=(int)result;
	snprintf(race.path,sizeof(race.path),"loop%d",race.index);
	r=file_ioctl(control,LOOP_CTL_ADD,UINT64_MAX,NULL,&result);
	check(!r&&result>=0&&result<LOOP_LIMIT,
		"add an unrelated loop for the remove hook filter");
	if(!r&&result>=0&&result<LOOP_LIMIT)other_index=(int)result;
	loop_set_remove_test_hook(loop_control_remove_hook,&race);
	if(other_index>=0){
		aux_remove.index=other_index;
		completion_init(&aux_remove.done,"loop-remove-filter-aux");
		aux_task=task_create_kernel_ex("loop-remove-filter-aux",
			loop_aux_remove_worker,&aux_remove,TASK_PRIORITY_DEFAULT,false);
		aux_started=aux_task&&!task_start(aux_task);
		check(aux_started,"start an unrelated loop remove in the remove hook window");
		if(aux_started){
			r=wait_for_completion_timeout(&aux_remove.done,1000);
			check(!r,"the remove hook filter allows unrelated loop removes");
			if(r){
				complete(&race.release_remove);
				release_sent=true;
				(void)task_join(aux_task,NULL);
				aux_task=NULL;
				goto out;
			}
			check(!task_join(aux_task,&code)&&!code&&!aux_remove.result,
				"the unrelated loop remove completes cleanly");
			if(!aux_remove.result)other_index=-1;
			aux_task=NULL;
		}else if(aux_task){
			task_free(aux_task);
			aux_task=NULL;
			goto out;
		}
	}
	remover=task_create_kernel_ex("loop-control-remove",loop_control_remove_worker,
		&race,TASK_PRIORITY_DEFAULT,false);
	remover_started=check(remover&&!task_start(remover),
		"start LOOP_CTL_REMOVE for the remove/configure race");
	r=remover_started?wait_for_completion_timeout(&race.remove_started,1000):ETIMEDOUT;
	check(!r,"LOOP_CTL_REMOVE reaches its removal state handshake");
	if(!r){
		race.configure_result=loop_configure_slot((unsigned)race.index,
			&config,NULL,0);
		check(race.configure_result==EBUSY,
			"Configure rejects a slot while LOOP_CTL_REMOVE is removing it");
	}
	complete(&race.release_remove);
	release_sent=true;
	loop_set_remove_test_hook(NULL,NULL);
	if(remover_started){
		r=wait_for_completion_timeout(&race.done,1000);
		check(!r,"LOOP_CTL_REMOVE completes after configure is rejected");
		check(!task_join(remover,&code)&&!code&&race.remove_result==0,
			"LOOP_CTL_REMOVE frees the guarded loop slot");
		if(!race.remove_result)race.index=-1;
		remover=NULL;
		remover_started=false;
	}
	out:
	if(!release_sent)complete(&race.release_remove);
	loop_set_remove_test_hook(NULL,NULL);
	if(remover){
		if(remover_started)(void)task_join(remover,NULL);
		else task_free(remover);
		remover=NULL;
	}
	if(control){
		if(race.index>=0)(void)loop_ctl_remove_retry(control,
			(unsigned)race.index,&result);
		if(other_index>=0)(void)loop_ctl_remove_retry(control,
			(unsigned)other_index,&result);
		file_close(control);
	}
}

typedef struct loop_detach_rescan_race{
	gendisk*disk;
	gendisk*other_disk;
	char path[64];
	char other_path[64];
	int64_t instance;
	int64_t other_instance;
	completion partition_held;
	completion release_partition;
	completion detach_started;
	completion release_detach;
	completion rescan_entered;
	completion release_rescan;
	completion other_done;
	completion other_detach_done;
	int rescan_result;
	int detach_result;
	int other_detach_result;
}loop_detach_rescan_race;

static int loop_partition_holder(void*arg){
	loop_detach_rescan_race*race=arg;
	if(mutex_lock(&race->disk->partition_lock))return EBUSY;
	complete(&race->partition_held);
	(void)wait_for_completion(&race->release_partition);
	mutex_unlock(&race->disk->partition_lock);
	return 0;
}

static int loop_rescan_worker(void*arg){
	loop_detach_rescan_race*race=arg;
	race->rescan_result=blk_rescan_partitions(race->disk);
	return 0;
}

static int loop_other_rescan_worker(void*arg){
	loop_detach_rescan_race*race=arg;
	(void)blk_rescan_partitions(race->other_disk);
	complete(&race->other_done);
	return 0;
}

static int loop_other_detach_worker(void*arg){
	loop_detach_rescan_race*race=arg;
	race->other_detach_result=loop_object_detach_retry(race->other_path,
		race->other_instance);
	complete(&race->other_detach_done);
	return 0;
}

static unsigned loop_partition_count(gendisk*disk){
	unsigned count=0;
	if(!disk)return 0;
	if(mutex_lock(&disk->partition_lock))return UINT_MAX;
	for(unsigned i=0;i<BLOCK_MAX_PARTITIONS;i++)
		if(disk->partitions[i])count++;
	mutex_unlock(&disk->partition_lock);
	return count;
}

static int loop_detach_worker(void*arg){
	loop_detach_rescan_race*race=arg;
	race->detach_result=loop_object_detach_retry(race->path,race->instance);
	return 0;
}

static void loop_detach_window_hook(gendisk*disk,void*arg){
	loop_detach_rescan_race*race=arg;
	if(disk!=race->disk)return;
	complete(&race->detach_started);
	(void)wait_for_completion(&race->release_detach);
}

static void loop_rescan_gate_hook(gendisk*disk,void*arg){
	loop_detach_rescan_race*race=arg;
	if(disk!=race->disk)return;
	complete(&race->rescan_entered);
	(void)wait_for_completion(&race->release_rescan);
}

static __attribute__((noinline)) void loop_detach_rescan_test(file*backing){
	uint8_t mbr[BLOCK_SECTOR_SIZE]={0};
	static loop_detach_rescan_race race;
	file*files[]={backing};
	file*other_backing=NULL;
	gendisk*disk,*part;
	task*holder=NULL,*rescan=NULL,*detach=NULL,*other_rescan=NULL,*other_detach=NULL;
	bool holder_started=false,rescan_started=false,detach_started=false;
	bool other_started=false,other_detach_started=false;
	bool release_sent=false,release_detach_sent=false,
		release_rescan_sent=false,gate_entered=false;
	ipcbus_writer w;
	const void*data;
	const char*created;
	size_t len;
	int64_t instance;
	int code;
	int r;
	memzero(&race,sizeof(race));
	mbr[446U+4U]=0x83U;
	mbr[446U+8U]=1U;
	mbr[446U+12U]=8U;
	mbr[510U]=0x55U,mbr[511U]=0xaaU;
	if(!check(!file_pwrite(backing,0,mbr,sizeof(mbr)),
		"write a partition table for the loop teardown race"))return;
	r=loop_object_request(&w,0,LOOP_REQ_BACKING|LOOP_REQ_RO|LOOP_REQ_AC,
		0,0,0,true,false,false);
	if(!r)r=loop_object_finish(&w,&data,&len);
	if(!r)r=loop_object_call(loop_object_root,"Create",data,len,files,1,&len);
	if(!check(!r,"create a partitioned loop for the teardown race")||r)return;
	created=ipcbus_view_string(ipcbus_view_get(
		ipcbus_view_root(reply,len,NULL),"path"),NULL);
	if(!created||strlcpy(race.path,created,sizeof(race.path))>=sizeof(race.path)||
		!ipcbus_view_int(ipcbus_view_get(ipcbus_view_root(reply,len,NULL),
		"instance"),&instance))goto out;
	race.instance=instance;
	disk=blk_disk_get_by_name(race.path+strlen(loop_object_root)+1);
	if(!check(disk!=NULL,"find the loop disk before the teardown race")||!disk)goto out;
	race.disk=disk;
	blk_disk_put(disk);
	r=shmem_file_create("loop-rescan-filter",4U*BLOCK_SECTOR_SIZE,
		FILE_READ|FILE_WRITE,&other_backing);
	check(!r,"create backing for the unrelated rescan loop");
	if(!r){
		race.other_path[0]=0;
		race.other_instance=0;
		r=loop_object_create_loop(other_backing,race.other_path,
			sizeof(race.other_path),&race.other_instance);
		check(!r,"create an unrelated loop for the rescan hook filter");
		if(!r){
			disk=blk_disk_get_by_name(race.other_path+strlen(loop_object_root)+1);
			if(!check(disk!=NULL,"find the unrelated loop disk for the rescan hook filter")||!disk)
				goto out;
			race.other_disk=disk;
			blk_disk_put(disk);
		}
	}
	part=race.disk->partitions[0];
	if(check(part!=NULL,"find the loop partition for failed detach restore")){
		spinlock_lock(&part->lifetime_lock);
		part->openers++;
		spinlock_unlock(&part->lifetime_lock);
		check(loop_object_detach(race.path,race.instance)==EBUSY,
			"detach refuses an open loop partition");
		spinlock_lock(&part->lifetime_lock);
		part->openers--;
		spinlock_unlock(&part->lifetime_lock);
		check(!blk_rescan_partitions(race.disk),
			"a failed detach leaves a live loop rescanable");
	}
	mbr[446U+8U]=2U;
	if(!check(!file_pwrite(backing,0,mbr,sizeof(mbr)),
		"change the partition before the concurrent rescan"))goto out;
	completion_init(&race.partition_held,"loop-race-partition-held");
	completion_init(&race.release_partition,"loop-race-partition-release");
	completion_init(&race.detach_started,"loop-race-detach-started");
	completion_init(&race.release_detach,"loop-race-detach-release");
	completion_init(&race.rescan_entered,"loop-race-rescan-entered");
	completion_init(&race.release_rescan,"loop-race-rescan-release");
	completion_init(&race.other_done,"loop-race-rescan-other-done");
	completion_init(&race.other_detach_done,"loop-race-detach-other-done");
	holder=task_create_kernel_ex("loop-race-partition-holder",
		loop_partition_holder,&race,TASK_PRIORITY_DEFAULT,false);
	rescan=task_create_kernel_ex("loop-race-rescan",loop_rescan_worker,
		&race,TASK_PRIORITY_DEFAULT,false);
	detach=task_create_kernel_ex("loop-race-detach",loop_detach_worker,
		&race,TASK_PRIORITY_DEFAULT,false);
	if(holder&&rescan&&detach&&!task_start(holder))holder_started=true;
	check(holder_started,"start the partition-lock holder for the teardown race");
	r=holder_started?wait_for_completion_timeout(&race.partition_held,1000):ETIMEDOUT;
	check(!r,"partition-lock holder reaches the teardown race");
	if(r)goto release;
	loop_set_detach_test_hook(loop_detach_window_hook,&race);
	blk_rescan_test_set_hook(loop_rescan_gate_hook,&race);
	if(detach&&!task_start(detach))detach_started=true;
	check(detach_started,"start the loop detach");
	task_yield();
	complete(&race.release_partition);
	release_sent=true;
	if(detach_started)check(!wait_for_completion_timeout(&race.detach_started,1000),
		"pause detach after partition removal before state teardown");
	if(rescan&&!task_start(rescan))rescan_started=true;
	check(rescan_started,"start the partition rescan in the teardown window");
	if(rescan_started)gate_entered=!wait_for_completion_timeout(
		&race.rescan_entered,1000);
	check(!gate_entered,"rescan gate rejects the post-teardown window");
	if(gate_entered){
		complete(&race.release_rescan);
		release_rescan_sent=true;
	}
	if(race.other_disk&&!release_rescan_sent){
		other_rescan=task_create_kernel_ex("loop-race-rescan-other",
			loop_other_rescan_worker,&race,TASK_PRIORITY_DEFAULT,false);
		other_started=other_rescan&&!task_start(other_rescan);
		check(other_started,"start an unrelated loop rescan in the gate window");
		if(other_started){
			r=wait_for_completion_timeout(&race.other_done,1000);
			check(!r,"a disk filter keeps unrelated loop rescans unblocked");
			complete(&race.release_rescan);
			release_rescan_sent=true;
			check(!task_join(other_rescan,&code)&&!code,
				"join the unrelated loop rescan");
			other_rescan=NULL;
		}else if(other_rescan){
			task_free(other_rescan);
			other_rescan=NULL;
		}
	}
	if(race.other_disk&&!release_detach_sent){
		other_detach=task_create_kernel_ex("loop-race-detach-other",
			loop_other_detach_worker,&race,TASK_PRIORITY_DEFAULT,false);
		other_detach_started=other_detach&&!task_start(other_detach);
		check(other_detach_started,
			"start an unrelated loop detach in the detach hook window");
		if(other_detach_started){
			r=wait_for_completion_timeout(&race.other_detach_done,1000);
			check(!r,"a disk filter keeps unrelated loop detaches unblocked");
			if(r){
				complete(&race.release_detach);
				release_detach_sent=true;
			}
			check(!task_join(other_detach,&code)&&!code,
				"join the unrelated loop detach");
			other_detach=NULL;
		}else if(other_detach){
			task_free(other_detach);
			other_detach=NULL;
		}
	}
	if(!release_detach_sent){
		complete(&race.release_detach);
		release_detach_sent=true;
	}
release:
	if(detach_started&&!release_detach_sent)complete(&race.release_detach);
	if(!release_rescan_sent)complete(&race.release_rescan);
	loop_set_detach_test_hook(NULL,NULL);
	blk_rescan_test_set_hook(NULL,NULL);
	if(holder_started&&!release_sent)complete(&race.release_partition);
	if(holder_started)check(!task_join(holder,&code)&&!code,
		"release the partition-lock holder");
	if(rescan_started)check(!task_join(rescan,&code)&&!code,
		"join the concurrent partition rescan");
	if(detach_started)check(!task_join(detach,&code)&&!code,
		"join the concurrent loop detach");
	if(holder)if(!holder_started)task_free(holder);
	if(rescan)if(!rescan_started)task_free(rescan);
	if(detach)if(!detach_started)task_free(detach);
	if(detach_started)check(race.detach_result==0&&
		!loop_object_configured(race.path),
		"detach and rescan complete without stale partition teardown");
	if(detach_started)check(loop_partition_count(race.disk)==0,
		"detach leaves no registered loop partitions");
	if(rescan_started)check(race.rescan_result==0||race.rescan_result==ENODEV||
		race.rescan_result==EILSEQ||race.rescan_result==ENXIO||
		race.rescan_result==EIO,
		"the concurrent rescan returns a bounded result");
out:
	if(race.other_path[0]&&loop_object_configured(race.other_path))
		(void)loop_object_detach_retry(race.other_path,race.other_instance);
	if(loop_object_configured(race.path))
		(void)loop_object_detach_retry(race.path,race.instance);
	if(other_backing)file_unref(other_backing);
}

static __attribute__((noinline)) void loop_autoclear_scope_test(file*backing){
	static char keeper[64],trigger[64];
	static int64_t keeper_instance,trigger_instance;
	file*files[]={backing};
	file*opened=NULL;
	ipcbus_writer w;
	ipcbus_view view;
	const void*data;
	const char*created;
	size_t len;
	bool autoclear=false;
	char dev[64];
	int r;
	if(!backing)return;
	keeper[0]=trigger[0]=0;
	keeper_instance=trigger_instance=0;
	r=loop_object_request(&w,0,LOOP_REQ_BACKING,0,0,0,true,true,false);
	if(!r)r=loop_object_finish(&w,&data,&len);
	if(!r)r=loop_object_call(loop_object_root,"Create",data,len,files,1,&len);
	if(!check(!r,"create a default autoclear keeper loop")||r)goto out;
	created=ipcbus_view_string(ipcbus_view_get(ipcbus_view_root(reply,len,NULL),"path"),NULL);
	if(!check(created&&strlcpy(keeper,created,sizeof(keeper))<sizeof(keeper)&&
		ipcbus_view_int(ipcbus_view_get(ipcbus_view_root(reply,len,NULL),
		"instance"),&keeper_instance),
		"the keeper loop reply includes path and instance"))goto out;
	check(!loop_object_get(keeper,"Backing",&view)&&
		ipcbus_view_bool(ipcbus_view_get(view,"autoclear"),&autoclear)&&autoclear,
		"the keeper loop has default autoclear enabled");
	r=loop_object_request(&w,0,LOOP_REQ_BACKING,0,0,0,true,true,false);
	if(!r)r=loop_object_finish(&w,&data,&len);
	if(!r)r=loop_object_call(loop_object_root,"Create",data,len,files,1,&len);
	if(!check(!r,"create a default autoclear trigger loop")||r)goto out;
	created=ipcbus_view_string(ipcbus_view_get(ipcbus_view_root(reply,len,NULL),"path"),NULL);
	if(!check(created&&strlcpy(trigger,created,sizeof(trigger))<sizeof(trigger)&&
		ipcbus_view_int(ipcbus_view_get(ipcbus_view_root(reply,len,NULL),
		"instance"),&trigger_instance),
		"the trigger loop reply includes path and instance"))goto out;
	snprintf(dev,sizeof(dev),"/dev/%s",trigger+strlen(loop_object_root)+1);
	r=file_open(NULL,&opened,dev,FILE_READ);
	check(!r&&opened&&!file_close(opened),
		"open and close the triggering autoclear loop");
	opened=NULL;
	for(unsigned i=0;i<500&&loop_object_configured(trigger);i++)task_msleep(10);
	check(!loop_object_configured(trigger),
		"an autoclear loop detaches after its own last close");
	task_msleep(50);
	check(loop_object_configured(keeper),
		"an unopened autoclear loop survives another loop's last close");
out:
	if(opened)file_close(opened);
	if(keeper[0]&&loop_object_configured(keeper))
		(void)loop_object_detach_retry(keeper,keeper_instance);
	if(trigger[0]&&loop_object_configured(trigger))
		(void)loop_object_detach_retry(trigger,trigger_instance);
}

typedef struct loop_post_reserve_clr_race{
	char disk_name[FILE_NAME_MAX];
	char dev[64];
	completion reserved;
	completion release_reserve;
	completion opened;
	completion release_opened;
	file*opened_file;
	int open_result;
}loop_post_reserve_clr_race;

static void loop_post_reserve_clr_hook(gendisk*disk,void*arg){
	loop_post_reserve_clr_race*race=arg;
	if(!disk||strcmp(disk->name,race->disk_name))return;
	complete(&race->reserved);
	(void)wait_for_completion(&race->release_reserve);
}

static int loop_post_reserve_clr_worker(void*arg){
	loop_post_reserve_clr_race*race=arg;
	race->open_result=file_open(NULL,&race->opened_file,race->dev,FILE_RW);
	complete(&race->opened);
	(void)wait_for_completion(&race->release_opened);
	if(race->opened_file){
		file_close(race->opened_file);
		race->opened_file=NULL;
	}
	return 0;
}

static __attribute__((noinline)) void loop_open_reserve_clr_fd_test(file*backing){
	static loop_post_reserve_clr_race race;
	static uint8_t expected[BLOCK_SECTOR_SIZE],readback[BLOCK_SECTOR_SIZE];
	file*control=NULL,*first=NULL;
	mm_struct*mm=NULL;
	task*current=task_current(),*opener=NULL;
	fd_table*saved_files=current?current->files:NULL;
	bool own_files=false,opener_started=false;
	bool release_reserve_sent=false,release_opened_sent=false;
	uintn_t address=0x5c000000U;
	int backing_fd=-1,number=-1,code,r;
	intn_t result=-1;
	struct loop_config config={0};
	struct loop_info64 status={0};
	struct loop_backing_info info={0};
	if(!backing)return;
	memzero(&race,sizeof(race));
	completion_init(&race.reserved,"loop-post-reserve");
	completion_init(&race.release_reserve,"loop-post-reserve-rel");
	completion_init(&race.opened,"loop-post-reserve-opened");
	completion_init(&race.release_opened,"loop-post-reserve-close");
	if(current&&!current->files){
		current->files=fdtable_new();
		own_files=current->files!=NULL;
	}
	if(!check(current&&current->files,
		"descriptor table for open-reserve CLR_FD test"))goto out;
	if(!check(!file_pread(backing,0,expected,sizeof(expected)),
		"read backing sample for open-reserve CLR_FD test"))goto out;
	mm=mm_new();
	if(!check(mm&&!mm_map_area(mm,address,PAGE_SIZE,VM_READ|VM_WRITE,
		VM_PRIVATE|VM_ANON,NULL,0),
		"map ioctl buffer for open-reserve CLR_FD test"))goto out;
	r=file_open(NULL,&control,"/dev/loop-control",FILE_RW);
	if(!check(!r,"open loop-control for open-reserve CLR_FD test")||r)goto out;
	r=file_ioctl(control,LOOP_CTL_GET_FREE,0,NULL,&result);
	if(!check(!r&&result>=0&&result<LOOP_LIMIT,
		"allocate loop for open-reserve CLR_FD test")||r)goto out;
	number=(int)result;
	snprintf(race.disk_name,sizeof(race.disk_name),"loop%d",number);
	snprintf(race.dev,sizeof(race.dev),"/dev/loop%d",number);
	backing_fd=fd_install(file_ref(backing),0,0);
	if(!check(backing_fd>=0,"install backing FD for open-reserve CLR_FD test"))goto out;
	r=file_open(NULL,&first,race.dev,FILE_RW);
	if(!check(!r&&first,"open owner A for open-reserve CLR_FD test")||r)goto out;
	config.fd=(uint32_t)backing_fd;
	r=mm_write_user(mm,address,&config,sizeof(config));
	if(!r)r=file_ioctl(first,LOOP_CONFIGURE,address,mm,&result);
	if(!check(!r,"configure loop for open-reserve CLR_FD test")||r)goto out;
	blk_disk_test_set_post_reserve_hook(loop_post_reserve_clr_hook,&race);
	opener=task_create_kernel_ex("loop-post-reserve-b",
		loop_post_reserve_clr_worker,&race,TASK_PRIORITY_DEFAULT,false);
	opener_started=opener&&!task_start(opener);
	check(opener_started,"start opener B for open-reserve CLR_FD test");
	if(!opener_started)goto out;
	r=wait_for_completion_timeout(&race.reserved,1000);
	check(!r,"opener B pauses right after open_reserve");
	if(r)goto out;
	check(!file_ioctl(first,LOOP_CLR_FD,0,NULL,&result),
		"owner A calls LOOP_CLR_FD while opener B holds a reservation");
	file_close(first),first=NULL;
	complete(&race.release_reserve),release_reserve_sent=true;
	blk_disk_test_set_post_reserve_hook(NULL,NULL);
	r=wait_for_completion_timeout(&race.opened,1000);
	check(!r&&!race.open_result&&race.opened_file,
		"opener B finishes opening after owner A clears");
	if(!r&&!race.open_result&&race.opened_file){
		memzero(&status,sizeof(status));
		r=file_ioctl(race.opened_file,LOOP_GET_STATUS64,address,mm,&result);
		if(!r)r=mm_copy_from_user(mm,&status,address,sizeof(status));
		check(!r&&(status.lo_flags&LO_FLAGS_AUTOCLEAR),
			"opener B can still query status and observes autoclear");
		check(!file_pread(race.opened_file,0,readback,sizeof(readback))&&
			!memcmp(readback,expected,sizeof(readback)),
			"opener B can still perform I/O after owner A clears");
		status.lo_flags&=~(uint32_t)LO_FLAGS_AUTOCLEAR;
		r=mm_write_user(mm,address,&status,sizeof(status));
		if(!r)r=file_ioctl(race.opened_file,LOOP_SET_STATUS64,address,mm,&result);
		check(!r,"opener B clears autoclear via LOOP_SET_STATUS64");
		memzero(&status,sizeof(status));
		if(!file_ioctl(race.opened_file,LOOP_GET_STATUS64,address,mm,&result)&&
			!mm_copy_from_user(mm,&status,address,sizeof(status)))
			check(!(status.lo_flags&LO_FLAGS_AUTOCLEAR),
				"LOOP_GET_STATUS64 reflects autoclear cleared by opener B");
		else check(false,"LOOP_GET_STATUS64 reflects autoclear cleared by opener B");
	}
	complete(&race.release_opened),release_opened_sent=true;
	check(!task_join(opener,&code)&&!code,"join opener B");
	opener=NULL,opener_started=false;
	task_msleep(120);
	check(!loop_backing_info(race.disk_name,&info)&&info.configured,
		"loop stays configured after opener B clears autoclear and closes");
out:
	if(!release_reserve_sent)complete(&race.release_reserve);
	if(!release_opened_sent)complete(&race.release_opened);
	blk_disk_test_set_post_reserve_hook(NULL,NULL);
	if(opener){
		if(opener_started)(void)task_join(opener,NULL);
		else task_free(opener);
	}
	if(first)file_close(first);
	if(number>=0){
		int dr=loop_detach(race.disk_name);
		for(unsigned i=0;dr==EBUSY&&i<100;i++){
			task_msleep(10);
			dr=loop_detach(race.disk_name);
		}
		if(control&&!loop_ctl_remove_retry(control,(unsigned)number,&result))
			number=-1;
	}
	if(backing_fd>=0)fd_close(backing_fd);
	if(control)file_close(control);
	if(mm)mm_unref(mm);
	if(own_files&&current){
		fd_table*owned=current->files;
		current->files=saved_files;
		fdtable_unref(owned);
	}
}

static __attribute__((noinline)) void loop_partition_autoclear_test(void){
	static uint8_t mbr[BLOCK_SECTOR_SIZE];
	static uint8_t pat1[BLOCK_SECTOR_SIZE],pat2[BLOCK_SECTOR_SIZE],buf[BLOCK_SECTOR_SIZE];
	file*backing=NULL,*control=NULL,*whole=NULL,*p1=NULL,*p2=NULL;
	mm_struct*mm=NULL;
	task*current=task_current();
	fd_table*saved_files=current?current->files:NULL;
	bool own_files=false;
	uintn_t address=0x5c000000U;
	int backing_fd=-1,number=-1,r;
	intn_t result=-1;
	char disk_name[FILE_NAME_MAX],dev[64],dev1[64],dev2[64];
	struct loop_config config={0};
	struct loop_backing_info info={0};
	memzero(mbr,sizeof(mbr));
	memset(pat1,0x11,sizeof(pat1));
	memset(pat2,0x22,sizeof(pat2));
	mbr[446U+4U]=0x83U,mbr[446U+8U]=1U,mbr[446U+12U]=8U;
	mbr[462U+4U]=0x83U,mbr[462U+8U]=9U,mbr[462U+12U]=8U;
	mbr[510U]=0x55U,mbr[511U]=0xaaU;
	if(current&&!current->files){
		current->files=fdtable_new();
		own_files=current->files!=NULL;
	}
	if(!check(current&&current->files,
		"descriptor table for partition autoclear test"))goto out;
	r=shmem_file_create("loop-part-ac",32U*BLOCK_SECTOR_SIZE,
		FILE_READ|FILE_WRITE,&backing);
	if(!check(!r&&backing,"create 2-partition backing for autoclear test")||r)goto out;
	if(!check(!file_pwrite(backing,0,mbr,sizeof(mbr))&&
		!file_pwrite(backing,BLOCK_SECTOR_SIZE,pat1,sizeof(pat1))&&
		!file_pwrite(backing,9U*BLOCK_SECTOR_SIZE,pat2,sizeof(pat2)),
		"populate 2-partition MBR backing"))goto out;
	mm=mm_new();
	if(!check(mm&&!mm_map_area(mm,address,PAGE_SIZE,VM_READ|VM_WRITE,
		VM_PRIVATE|VM_ANON,NULL,0),
		"map ioctl buffer for partition autoclear test"))goto out;
	r=file_open(NULL,&control,"/dev/loop-control",FILE_RW);
	if(!check(!r,"open loop-control for partition autoclear test")||r)goto out;
	r=file_ioctl(control,LOOP_CTL_GET_FREE,0,NULL,&result);
	if(!check(!r&&result>=0&&result<LOOP_LIMIT,
		"allocate loop for partition autoclear test")||r)goto out;
	number=(int)result;
	snprintf(disk_name,sizeof(disk_name),"loop%d",number);
	snprintf(dev,sizeof(dev),"/dev/loop%d",number);
	snprintf(dev1,sizeof(dev1),"/dev/loop%d1",number);
	snprintf(dev2,sizeof(dev2),"/dev/loop%d2",number);
	backing_fd=fd_install(file_ref(backing),0,0);
	if(!check(backing_fd>=0,"install backing FD for partition autoclear test"))goto out;
	for(unsigned mode=0;mode<2;mode++){
		bool clr_fd_mode=mode==0;
		r=file_open(NULL,&whole,dev,FILE_RW);
		if(!check(!r&&whole,clr_fd_mode?
			"open whole loop for partition CLR_FD test":
			"open whole loop for partition ordinary autoclear test")||r)goto out;
		memzero(&config,sizeof(config));
		config.fd=(uint32_t)backing_fd;
		config.info.lo_flags=LO_FLAGS_PARTSCAN|(clr_fd_mode?0U:LO_FLAGS_AUTOCLEAR);
		r=mm_write_user(mm,address,&config,sizeof(config));
		if(!r)r=file_ioctl(whole,LOOP_CONFIGURE,address,mm,&result);
		if(!check(!r,clr_fd_mode?
			"configure 2-partition loop for CLR_FD test":
			"configure 2-partition loop for ordinary autoclear test")||r)goto out;
		r=file_open(NULL,&p2,dev2,FILE_READ);
		if(!check(!r&&p2,clr_fd_mode?
			"open partition 2 before whole CLR_FD":
			"open partition 2 before closing autoclear whole")||r)goto out;
		if(clr_fd_mode){
			check(!file_ioctl(whole,LOOP_CLR_FD,0,NULL,&result),
				"LOOP_CLR_FD on whole while partition 2 is open");
			check(!file_pread(p2,0,buf,sizeof(buf))&&!memcmp(buf,pat2,sizeof(buf)),
				"partition 2 I/O continues right after whole CLR_FD");
		}
		file_close(whole),whole=NULL;
		task_msleep(180);
		check(!loop_backing_info(disk_name,&info)&&info.configured,clr_fd_mode?
			"loop stays bound after whole CLR_FD while partition 2 is open":
			"autoclear loop stays bound after whole close while partition 2 is open");
		check(!file_pread(p2,0,buf,sizeof(buf))&&!memcmp(buf,pat2,sizeof(buf)),
			clr_fd_mode?
			"partition 2 I/O succeeds after whole closes under CLR_FD":
			"partition 2 I/O succeeds after whole closes under autoclear");
		r=file_open(NULL,&p1,dev1,FILE_READ);
		check(!r&&p1&&!file_pread(p1,0,buf,sizeof(buf))&&
			!memcmp(buf,pat1,sizeof(buf)),clr_fd_mode?
			"partition 1 stays visible and readable while partition 2 holds CLR_FD":
			"partition 1 stays visible and readable while partition 2 holds autoclear");
		if(p1)file_close(p1),p1=NULL;
		task_msleep(80);
		check(!file_pread(p2,0,buf,sizeof(buf))&&!memcmp(buf,pat2,sizeof(buf)),
			clr_fd_mode?
			"partition 2 remains usable after partition 1 probe under CLR_FD":
			"partition 2 remains usable after partition 1 probe under autoclear");
		file_close(p2),p2=NULL;
		for(unsigned i=0;i<300&&!loop_backing_info(disk_name,&info)&&info.configured;i++)
			task_msleep(10);
		check(!loop_backing_info(disk_name,&info)&&!info.configured,clr_fd_mode?
			"loop detaches after partition 2 closes under CLR_FD":
			"loop detaches after partition 2 closes under autoclear");
		check(file_open(NULL,&p1,dev1,FILE_READ)==ENOENT&&
			file_open(NULL,&p2,dev2,FILE_READ)==ENOENT,clr_fd_mode?
			"partitions disappear after CLR_FD final detach":
			"partitions disappear after autoclear final detach");
		if(p1)file_close(p1),p1=NULL;
		if(p2)file_close(p2),p2=NULL;
	}
out:
	if(p1)file_close(p1);
	if(p2)file_close(p2);
	if(whole)file_close(whole);
	if(number>=0){
		int dr=loop_detach(disk_name);
		for(unsigned i=0;dr==EBUSY&&i<100;i++){
			task_msleep(10);
			dr=loop_detach(disk_name);
		}
		if(control&&!loop_ctl_remove_retry(control,(unsigned)number,&result))
			number=-1;
	}
	if(backing_fd>=0)fd_close(backing_fd);
	if(control)file_close(control);
	if(backing)file_close(backing);
	if(mm)mm_unref(mm);
	if(own_files&&current){
		fd_table*owned=current->files;
		current->files=saved_files;
		fdtable_unref(owned);
	}
}

typedef struct loop_close_barrier_race{
	char disk_name[FILE_NAME_MAX];
	completion closing;
	completion release_close;
	file*target;
}loop_close_barrier_race;

static void loop_close_barrier_hook(gendisk*disk,void*arg){
	loop_close_barrier_race*race=arg;
	if(!disk||strcmp(disk->name,race->disk_name))return;
	complete(&race->closing);
	(void)wait_for_completion(&race->release_close);
}

static int loop_close_barrier_worker(void*arg){
	loop_close_barrier_race*race=arg;
	if(race->target){
		file_close(race->target);
		race->target=NULL;
	}
	return 0;
}

static __attribute__((noinline)) void loop_close_reuse_and_flags_test(file*backing){
	static loop_close_barrier_race race;
	static char created_path[64],flags_path[64],slot_path[64];
	file*control=NULL,*opened=NULL,*reopen=NULL,*files[]={backing};
	gendisk*pin=NULL;
	mm_struct*mm=NULL;
	task*current=task_current(),*closer=NULL;
	fd_table*saved_files=current?current->files:NULL;
	bool own_files=false,closer_started=false,release_sent=true;
	uintn_t address=0x5c000000U;
	int backing_fd=-1,number=-1,code,r;
	intn_t result=-1;
	int64_t created_instance=0,flags_instance=0,slot_instance=0;
	char disk_name[FILE_NAME_MAX],dev[64],flags_dev[64];
	struct loop_config config={0};
	struct loop_backing_info info={0};
	ipcbus_writer w;
	ipcbus_view view;
	const void*data;
	const char*created;
	size_t len;
	if(!backing)return;
	created_path[0]=flags_path[0]=slot_path[0]=0;
	if(current&&!current->files){
		current->files=fdtable_new();
		own_files=current->files!=NULL;
	}
	if(!check(current&&current->files,
		"descriptor table for close reuse/flags test"))goto out;
	mm=mm_new();
	if(!check(mm&&!mm_map_area(mm,address,PAGE_SIZE,VM_READ|VM_WRITE,
		VM_PRIVATE|VM_ANON,NULL,0),
		"map ioctl buffer for close reuse/flags test"))goto out;
	backing_fd=fd_install(file_ref(backing),0,0);
	if(!check(backing_fd>=0,"install backing FD for close reuse/flags test"))goto out;
	r=file_open(NULL,&control,"/dev/loop-control",FILE_RW);
	if(!check(!r,"open loop-control for close reuse/flags test")||r)goto out;
	r=file_ioctl(control,LOOP_CTL_GET_FREE,0,NULL,&result);
	if(!check(!r&&result>=0&&result<LOOP_LIMIT,
		"allocate unbound slot for close reuse test")||r)goto out;
	number=(int)result;
	snprintf(disk_name,sizeof(disk_name),"loop%d",number);
	snprintf(dev,sizeof(dev),"/dev/loop%d",number);
	snprintf(slot_path,sizeof(slot_path),"%s/%s",loop_object_root,disk_name);

	/* 1. Unbound open/close paused at release barrier vs default Create. */
	r=file_open(NULL,&opened,dev,FILE_RW);
	if(!check(!r&&opened,"open registered unbound slot for close barrier")||r)goto out;
	memzero(&race,sizeof(race));
	strlcpy(race.disk_name,disk_name,sizeof(race.disk_name));
	completion_init(&race.closing,"loop-close-reuse");
	completion_init(&race.release_close,"loop-close-reuse-rel");
	race.target=opened,opened=NULL;
	release_sent=false;
	blk_disk_test_set_close_hook(loop_close_barrier_hook,&race);
	closer=task_create_kernel_ex("loop-close-reuse",
		loop_close_barrier_worker,&race,TASK_PRIORITY_DEFAULT,false);
	closer_started=closer&&!task_start(closer);
	check(closer_started,"start unbound close barrier task");
	if(!closer_started)goto out;
	r=wait_for_completion_timeout(&race.closing,1000);
	check(!r,"unbound close pauses at release barrier");
	if(r)goto out;
	r=loop_object_request(&w,0,LOOP_REQ_BACKING,0,0,0,true,true,false);
	if(!r)r=loop_object_finish(&w,&data,&len);
	if(!r)r=loop_object_call(loop_object_root,"Create",data,len,files,1,&len);
	if(check(!r,"default Create succeeds during unbound close barrier")){
		created=ipcbus_view_string(ipcbus_view_get(
			ipcbus_view_root(reply,len,NULL),"path"),NULL);
		check(created&&strlcpy(created_path,created,sizeof(created_path))<
			sizeof(created_path)&&
			ipcbus_view_int(ipcbus_view_get(
			ipcbus_view_root(reply,len,NULL),"instance"),&created_instance),
			"default Create reply includes path and instance");
	}
	complete(&race.release_close),release_sent=true;
	blk_disk_test_set_close_hook(NULL,NULL);
	check(!task_join(closer,&code)&&!code,"join unbound close barrier task");
	closer=NULL,closer_started=false;
	task_msleep(150);
	check(created_path[0]&&loop_object_configured(created_path),
		"stale unbound close does not detach a later Create binding");
	if(created_path[0]&&loop_object_configured(created_path))
		(void)loop_object_detach_retry(created_path,created_instance);
	created_path[0]=0;

	/* 2. Sequential unbound open/close then direct Configure on same slot. */
	r=file_open(NULL,&opened,dev,FILE_RW);
	check(!r&&opened&&!file_close(opened),
		"open and close unbound slot before direct Configure reuse");
	opened=NULL;
	if(check(!loop_object_get(slot_path,"Instance",&view)&&
		ipcbus_view_int(view,&slot_instance),
		"read slot Instance for direct Configure reuse")){
		r=loop_object_request(&w,slot_instance,LOOP_REQ_BACKING|LOOP_REQ_RO|
			LOOP_REQ_AC,0,0,0,true,true,false);
		if(!r)r=loop_object_finish(&w,&data,&len);
		if(!r)r=loop_object_call(slot_path,"Configure",data,len,files,1,&len);
		check(!r,"Configure reuses previously opened unbound slot with autoclear");
		task_msleep(150);
		check(loop_object_configured(slot_path),
			"reused slot configured with autoclear survives without a bound open");
		if(loop_object_configured(slot_path))
			(void)loop_object_detach_retry(slot_path,slot_instance);
	}

	/* 3. Live pre-configuration fd preserved + immediate rundown on last close. */
	r=file_open(NULL,&opened,dev,FILE_RW);
	if(!check(!r&&opened,"open pre-configuration fd on unbound slot")||r)goto out;
	memzero(&config,sizeof(config));
	config.fd=(uint32_t)backing_fd;
	config.info.lo_flags=LO_FLAGS_AUTOCLEAR;
	r=mm_write_user(mm,address,&config,sizeof(config));
	if(!r)r=file_ioctl(opened,LOOP_CONFIGURE,address,mm,&result);
	if(!check(!r,"LOOP_CONFIGURE with autoclear on pre-configuration fd")||r)goto out;
	pin=blk_disk_get_by_name(disk_name);
	check(pin!=NULL,"pin loop disk to observe immediate rundown on last close");
	file_close(opened),opened=NULL;
	r=file_open(NULL,&reopen,dev,FILE_READ);
	check(r==ENXIO,"last close of autoclear loop enters rundown immediately");
	if(reopen)file_close(reopen),reopen=NULL;
	if(check(!loop_object_get(slot_path,"Instance",&view)&&
		ipcbus_view_int(view,&slot_instance),
		"read slot Instance before rundown SetFlags check")){
		r=loop_object_request(&w,slot_instance,LOOP_REQ_AC|LOOP_REQ_DIO,
			0,0,0,false,false,false);
		if(!r)r=loop_object_finish(&w,&data,&len);
		if(!r)r=loop_object_call(slot_path,"SetFlags",data,len,NULL,0,&len);
		check(r==ENODEV,"SetFlags rejects a loop already in last-close rundown");
	}
	if(pin)blk_disk_put(pin),pin=NULL;
	for(unsigned i=0;i<300&&!loop_backing_info(disk_name,&info)&&info.configured;i++)
		task_msleep(10);
	check(!loop_backing_info(disk_name,&info)&&!info.configured,
		"live pre-configuration fd close detaches autoclear loop");

	/* 4. SetFlags disable/re-enable serialized with close barrier. */
	r=loop_object_request(&w,0,LOOP_REQ_BACKING|LOOP_REQ_RO|LOOP_REQ_AC,
		0,0,0,true,true,false);
	if(!r)r=loop_object_finish(&w,&data,&len);
	if(!r)r=loop_object_call(loop_object_root,"Create",data,len,files,1,&len);
	if(!check(!r,"create autoclear loop for SetFlags close barrier")||r)goto out;
	created=ipcbus_view_string(ipcbus_view_get(
		ipcbus_view_root(reply,len,NULL),"path"),NULL);
	if(!check(created&&strlcpy(flags_path,created,sizeof(flags_path))<
		sizeof(flags_path)&&
		ipcbus_view_int(ipcbus_view_get(
		ipcbus_view_root(reply,len,NULL),"instance"),&flags_instance),
		"SetFlags close barrier loop reply includes path and instance"))goto out;
	snprintf(flags_dev,sizeof(flags_dev),"/dev/%s",
		flags_path+strlen(loop_object_root)+1);
	r=file_open(NULL,&opened,flags_dev,FILE_READ);
	if(!check(!r&&opened,"open loop for SetFlags close barrier")||r)goto out;
	memzero(&race,sizeof(race));
	strlcpy(race.disk_name,flags_path+strlen(loop_object_root)+1,
		sizeof(race.disk_name));
	completion_init(&race.closing,"loop-close-flags");
	completion_init(&race.release_close,"loop-close-flags-rel");
	race.target=opened,opened=NULL;
	release_sent=false;
	blk_disk_test_set_close_hook(loop_close_barrier_hook,&race);
	closer=task_create_kernel_ex("loop-close-flags",
		loop_close_barrier_worker,&race,TASK_PRIORITY_DEFAULT,false);
	closer_started=closer&&!task_start(closer);
	check(closer_started,"start SetFlags close barrier task");
	if(!closer_started)goto out;
	r=wait_for_completion_timeout(&race.closing,1000);
	check(!r,"bound close pauses at release barrier for SetFlags");
	if(r)goto out;
	r=loop_object_request(&w,flags_instance,LOOP_REQ_AC|LOOP_REQ_DIO,
		0,0,0,false,false,false);
	if(!r)r=loop_object_finish(&w,&data,&len);
	if(!r)r=loop_object_call(flags_path,"SetFlags",data,len,NULL,0,&len);
	check(!r,"SetFlags disables autoclear before close commits");
	complete(&race.release_close),release_sent=true;
	blk_disk_test_set_close_hook(NULL,NULL);
	check(!task_join(closer,&code)&&!code,"join SetFlags close barrier task");
	closer=NULL,closer_started=false;
	r=loop_object_request(&w,flags_instance,LOOP_REQ_AC|LOOP_REQ_DIO,
		0,0,0,false,true,false);
	if(!r)r=loop_object_finish(&w,&data,&len);
	if(!r)r=loop_object_call(flags_path,"SetFlags",data,len,NULL,0,&len);
	check(!r,"SetFlags re-enables autoclear after non-autoclear close");
	task_msleep(150);
	check(loop_object_configured(flags_path),
		"re-enabling autoclear after close does not spuriously detach loop");
out:
	if(!release_sent)complete(&race.release_close);
	blk_disk_test_set_close_hook(NULL,NULL);
	if(closer){
		if(closer_started)(void)task_join(closer,NULL);
		else task_free(closer);
	}
	if(race.target){
		file_close(race.target);
		race.target=NULL;
	}
	if(pin)blk_disk_put(pin);
	if(reopen)file_close(reopen);
	if(opened)file_close(opened);
	if(created_path[0]&&loop_object_configured(created_path))
		(void)loop_object_detach_retry(created_path,created_instance);
	if(flags_path[0]&&loop_object_configured(flags_path))
		(void)loop_object_detach_retry(flags_path,flags_instance);
	if(number>=0){
		int dr=loop_detach(disk_name);
		for(unsigned i=0;dr==EBUSY&&i<100;i++){
			task_msleep(10);
			dr=loop_detach(disk_name);
		}
		if(control&&!loop_ctl_remove_retry(control,(unsigned)number,&result))
			number=-1;
	}
	if(backing_fd>=0)fd_close(backing_fd);
	if(control)file_close(control);
	if(mm)mm_unref(mm);
	if(own_files&&current){
		fd_table*owned=current->files;
		current->files=saved_files;
		fdtable_unref(owned);
	}
}

static uint8_t generic_close_backing[32U*BLOCK_SECTOR_SIZE];
static bool generic_close_rescan_retired;
static bool generic_close_release_saw_alive;
static unsigned generic_close_release_calls;

static int generic_close_submit(gendisk*d,bio*b){
	uint64_t off;
	(void)d;
	if(!b||b->sector>32U)return EINVAL;
	off=b->sector*BLOCK_SECTOR_SIZE;
	for(size_t i=0;i<b->vec_count;i++){
		if(off>sizeof(generic_close_backing)||
			b->vecs[i].len>sizeof(generic_close_backing)-off){
			bio_endio(b,EIO);
			return 0;
		}
		if(b->op==BIO_WRITE)
			memcpy(generic_close_backing+off,b->vecs[i].data,b->vecs[i].len);
		else
			memcpy(b->vecs[i].data,generic_close_backing+off,b->vecs[i].len);
		off+=b->vecs[i].len;
	}
	bio_endio(b,0);
	return 0;
}

static void generic_close_test_release(gendisk*d){
	__atomic_fetch_add(&generic_close_release_calls,1,__ATOMIC_ACQ_REL);
	if(!__atomic_load_n(&generic_close_rescan_retired,__ATOMIC_ACQUIRE)&&d){
		spinlock_lock(&d->lifetime_lock);
		if(d->registered&&!d->removing&&d->openers>0)
			generic_close_release_saw_alive=true;
		spinlock_unlock(&d->lifetime_lock);
	}
}

static const block_device_operations generic_close_rel_ops={
	.submit=generic_close_submit,
	.release=generic_close_test_release,
};

static const block_device_operations generic_close_null_ops={
	.submit=generic_close_submit,
};

static void generic_close_stop_probe(const char*name){
	gendisk*disk=blk_disk_get_by_name(name);
	if(!disk)return;
	blk_disk_probe_stop(disk);
	blk_disk_put(disk);
}

static __attribute__((noinline)) void generic_partition_close_rescan_test(void){
	static request_queue queue;
	static gendisk disk;
	file*part_fo=NULL;
	gendisk*pin=NULL,*still=NULL;
	bool disk_added=false;
	int r;

	for(unsigned mode=0;mode<2;mode++){
		bool with_release=mode==0;
		const char*name=with_release?"blkclose-rel":"blkclose-null";
		const char*part_name=with_release?"blkclose-rel1":"blkclose-null1";
		const char*part_dev=with_release?"/dev/blkclose-rel1":"/dev/blkclose-null1";
		memzero(generic_close_backing,sizeof(generic_close_backing));
		generic_close_backing[446U+4U]=0x83U;
		generic_close_backing[446U+8U]=1U;
		generic_close_backing[446U+12U]=8U;
		generic_close_backing[510U]=0x55U;
		generic_close_backing[511U]=0xaaU;
		memzero(&disk,sizeof(disk));
		blk_queue_init(&queue);
		strlcpy(disk.name,name,sizeof(disk.name));
		disk.dev=makedev(244,with_release?32U:48U);
		disk.capacity=32U;
		disk.logical_block_size=BLOCK_SECTOR_SIZE;
		disk.queue=&queue;
		disk.ops=with_release?&generic_close_rel_ops:&generic_close_null_ops;
		disk_added=false;
		part_fo=NULL,pin=NULL,still=NULL;
		generic_close_rescan_retired=false;
		generic_close_release_saw_alive=false;
		generic_close_release_calls=0;

		r=add_disk(&disk);
		if(!check(!r,with_release?
			"register generic disk with release callback for partition close test":
			"register generic disk without release callback for partition close test"))
			continue;
		disk_added=true;
		generic_close_stop_probe(name);
		generic_close_stop_probe(part_name);
		r=file_open(NULL,&part_fo,part_dev,FILE_READ);
		if(!check(!r&&part_fo,with_release?
			"open generic partition with release callback":
			"open generic partition without release callback"))goto cleanup;
		pin=blk_disk_get_by_name(part_name);
		if(!check(pin!=NULL,with_release?
			"hold registry pin on generic partition with release callback":
			"hold registry pin on generic partition without release callback"))goto cleanup;
		/* Replace partition 1 with partition 2 in a valid MBR so rescan retires part 1. */
		memzero(generic_close_backing+446U,16U);
		generic_close_backing[462U+4U]=0x83U;
		generic_close_backing[462U+8U]=9U;
		generic_close_backing[462U+12U]=8U;
		file_close(part_fo),part_fo=NULL;
		check(generic_close_release_calls==0&&!generic_close_release_saw_alive,
			with_release?
			"closing a partition does not call its parent release callback":
			"closing a partition without a release callback has no parent release");
		check(blk_rescan_partitions(&disk)==EBUSY,with_release?
			"rescan waits for the registry pin after generic release close":
			"rescan waits for the registry pin after generic NULL-release close");
		blk_disk_put(pin),pin=NULL;
		check(!blk_rescan_partitions(&disk),with_release?
			"rescan retires generic partition after release close and pin release":
			"rescan retires generic partition after NULL-release close and pin release");
		still=blk_disk_get_by_name(part_name);
		check(still==NULL,with_release?
			"generic release-callback partition disappears after rescan":
			"generic NULL-release partition disappears after rescan");
		if(still)blk_disk_put(still),still=NULL;
	cleanup:
		if(still)blk_disk_put(still),still=NULL;
		if(pin)blk_disk_put(pin),pin=NULL;
		if(part_fo)file_close(part_fo),part_fo=NULL;
		if(disk_added){
			int dr=del_disk(&disk);
			for(unsigned i=0;dr==EBUSY&&i<100;i++){
				task_msleep(10);
				dr=del_disk(&disk);
			}
			check(!dr,with_release?
				"unregister generic disk with release callback":
				"unregister generic disk without release callback");
		}
	}
}

typedef struct loop_hook_atomic_race{
	char path[64];
	bool replaced;
	completion callback_entered;
	completion callback_release;
	completion set_entered;
	completion set_done;
}loop_hook_atomic_race;

static void loop_hook_atomic_block(gendisk*disk,void*arg){
	loop_hook_atomic_race*race=arg;
	if(!disk||strcmp(disk->name,race->path+strlen(loop_object_root)+1))return;
	complete(&race->callback_entered);
	(void)wait_for_completion(&race->callback_release);
}

static void loop_hook_atomic_replacement(gendisk*disk,void*arg){
	loop_hook_atomic_race*race=arg;
	(void)disk;
	race->replaced=true;
}

static int loop_hook_atomic_opener(void*arg){
	loop_hook_atomic_race*race=arg;
	file*opened=NULL;
	char dev[64];
	snprintf(dev,sizeof(dev),"/dev/%s",race->path+strlen(loop_object_root)+1);
	(void)file_open(NULL,&opened,dev,FILE_READ);
	if(opened)file_close(opened);
	return 0;
}

static int loop_hook_atomic_setter(void*arg){
	loop_hook_atomic_race*race=arg;
	complete(&race->set_entered);
	loop_set_open_test_hook(loop_hook_atomic_replacement,race);
	complete(&race->set_done);
	return 0;
}

static __attribute__((noinline)) void loop_hook_atomic_test(file*backing){
	static loop_hook_atomic_race race;
	file*files[]={backing};
	ipcbus_writer w;
	const void*data;
	const char*created;
	size_t len;
	int64_t instance=0;
	task*opener=NULL,*setter=NULL;
	bool opener_started=false,setter_started=false,replacement_ok=false;
	file*opened=NULL;
	char dev[64];
	int code,r;
	if(!backing)return;
	memzero(&race,sizeof(race));
	completion_init(&race.callback_entered,"loop-hook-atomic-entered");
	completion_init(&race.callback_release,"loop-hook-atomic-release");
	completion_init(&race.set_entered,"loop-hook-atomic-set-entered");
	completion_init(&race.set_done,"loop-hook-atomic-set-done");
	r=loop_object_request(&w,0,LOOP_REQ_BACKING|LOOP_REQ_RO|LOOP_REQ_AC,
		0,0,0,true,false,false);
	if(!r)r=loop_object_finish(&w,&data,&len);
	if(!r)r=loop_object_call(loop_object_root,"Create",data,len,files,1,&len);
	if(!check(!r,"create a loop for the hook atomicity test")||r)return;
	created=ipcbus_view_string(ipcbus_view_get(ipcbus_view_root(reply,len,NULL),"path"),NULL);
	if(!created||strlcpy(race.path,created,sizeof(race.path))>=sizeof(race.path)||
		!ipcbus_view_int(ipcbus_view_get(ipcbus_view_root(reply,len,NULL),"instance"),&instance))
		goto out;
	snprintf(dev,sizeof(dev),"/dev/%s",race.path+strlen(loop_object_root)+1);
	loop_set_open_test_hook(loop_hook_atomic_block,&race);
	opener=task_create_kernel_ex("loop-hook-atomic-open",loop_hook_atomic_opener,
		&race,TASK_PRIORITY_DEFAULT,false);
	opener_started=opener&&!task_start(opener);
	check(opener_started,"start the hook atomicity opener");
	if(opener_started){
		r=wait_for_completion_timeout(&race.callback_entered,1000);
		check(!r,"the opener enters the registered test hook");
		if(!r){
			setter=task_create_kernel_ex("loop-hook-atomic-set",loop_hook_atomic_setter,
				&race,TASK_PRIORITY_DEFAULT,false);
			setter_started=setter&&!task_start(setter);
			check(setter_started,"start the concurrent hook replacement");
			if(setter_started){
				r=wait_for_completion_timeout(&race.set_entered,1000);
				check(!r,"the hook setter task starts");
				if(!r){
					r=wait_for_completion_timeout(&race.set_done,50);
					check(r==ETIMEDOUT,
						"hook replacement waits for the in-flight callback");
				}
			}
		}
	}
	complete(&race.callback_release);
	if(setter){
		if(setter_started){
			r=wait_for_completion_timeout(&race.set_done,1000);
			check(!r,"hook replacement completes after the callback drains");
			check(!task_join(setter,&code)&&!code,
				"join the hook replacement task");
			replacement_ok=!r&&!code;
		}else task_free(setter);
		setter=NULL;
	}
	if(opener){
		if(opener_started)check(!task_join(opener,&code)&&!code,
			"join the hook atomicity opener");
		else task_free(opener);
		opener=NULL;
	}
	if(replacement_ok){
		r=file_open(NULL,&opened,dev,FILE_READ);
		check(!r&&opened&&!file_close(opened),
			"reopen the loop after the hook swap");
		opened=NULL;
		check(race.replaced,
			"the replacement hook takes effect after the drain");
	}
	loop_set_open_test_hook(NULL,NULL);
out:
	if(opened)file_close(opened);
	if(loop_object_configured(race.path))
		(void)loop_object_detach_retry(race.path,instance);
}

static void ipcbus_loop_object_tests(void){
	static uint8_t pattern[8192],readback[512];
	file*backing=NULL,*readonly=NULL,*race_backing=NULL,*private_source=NULL;
	file*unaligned_source=NULL,*opened=NULL;
	file*files[1];
	ipcbus_writer w;
	ipcbus_view root,value,info;
	const void*data;
	const char*created;
	char path[64],other[64],third[64],fourth[64];
	char private_path[64],dev[32];
	int64_t count0,count,number,instance,instance_other,instance_third;
	int64_t cycle_a_instance=0,cycle_b_instance=0,private_instance=0;
	bool flag;
	size_t len;
	int r;

	third[0] = 0;
	private_path[0] = 0;
	instance_third = 0;
	for(size_t i=0;i<sizeof(pattern);i++)pattern[i]=(uint8_t)(i*7u+3u);
	r=shmem_file_create("loop-object-backing",sizeof(pattern),
		FILE_READ|FILE_WRITE,&backing);
	check(!r,"create a RAM-backed loop backing file");
	if(r)return;
	r=shmem_file_create("loop-object-race",32U*BLOCK_SECTOR_SIZE,
		FILE_READ|FILE_WRITE,&race_backing);
	check(!r,"create a partitioned loop race backing file");
	if(r)goto out;
	r=shmem_file_create("loop-object-readonly",512,FILE_READ,&readonly);
	check(!r,"create a read-only loop backing file");
	if(r)goto out;
	check(!file_pwrite(backing,0,pattern,sizeof(pattern)),
		"fill the loop backing file");
	loop_backing_release_detach_test(backing);
	loop_linux_ioctl_tests(backing);
	check(!shmem_file_create("loop-private-source",sizeof(pattern),
		FILE_READ|FILE_WRITE,&private_source),
		"create an independent source for the private loop copy");
	if(private_source){
		check(!file_pwrite(private_source,0,pattern,sizeof(pattern)),
			"fill the private loop source");
		shmem_allow_sealing(private_source);
		check(!shmem_add_seals(private_source,
			SHMEM_SEAL_SHRINK|SHMEM_SEAL_GROW|SHMEM_SEAL_SEAL),
			"seal the private loop source against resizing");
		private_source->flags=FILE_READ;
	}
	check(!shmem_file_create("loop-private-unaligned-source",
		sizeof(pattern)+1,FILE_READ|FILE_WRITE,&unaligned_source),
		"create an unaligned source for the failed private-copy attempt");
	if(unaligned_source){
		check(!file_pwrite(unaligned_source,0,pattern,sizeof(pattern)),
			"fill the unaligned private-loop source");
		shmem_allow_sealing(unaligned_source);
		check(!shmem_add_seals(unaligned_source,
			SHMEM_SEAL_SHRINK|SHMEM_SEAL_GROW|SHMEM_SEAL_SEAL),
			"seal the unaligned source against resizing");
		unaligned_source->flags=FILE_READ;
	}
	check(!loop_object_get(loop_object_root,"Count",&value)&&
		ipcbus_view_int(value,&count0),
		"loop root reports its configured count");

	check(!loop_object_get(loop_object_root,"Capabilities",&value)&&
		ipcbus_view_type(value)==IPCBUS_TYPE_MAP,
		"loop root publishes capabilities");
	check(!loop_object_get("/kernel/block/loop/loop0","Backing",&value)&&
		ipcbus_view_bool(ipcbus_view_get(value,"configured"),&flag)&&!flag,
		"an unused loop leaf has an unconfigured Backing");
	check(ipcbus_kproperty_get("/kernel/block/loop/loop0","Info",system_value,
		sizeof(system_value),&len,NULL)==ENODEV,
		"an unused loop leaf has no block Info");

	files[0]=backing;
	r=loop_object_request(&w,0,LOOP_REQ_BACKING|LOOP_REQ_OFFSET|
		LOOP_REQ_LIMIT|LOOP_REQ_BLOCK|LOOP_REQ_RO|LOOP_REQ_AC,
		512,2048,512,false,false,false);
	if(!r)r=loop_object_finish(&w,&data,&len);
	if(!r)r=loop_object_call(loop_object_root,"Create",data,len,files,1,
		&len);
	check(!r,"create a configured loop object from an FD");
	if(r)goto out;
	root=ipcbus_view_root(reply,len,NULL);
	created=ipcbus_view_string(ipcbus_view_get(root,"path"),NULL);
	check(created&&!strncmp(created,loop_object_root,
		strlen(loop_object_root))&&created[strlen(loop_object_root)]=='/',
		"loop Create returns the leaf path");
	if(!created||strlcpy(path,created,sizeof(path))>=sizeof(path))
		goto out;
	check(ipcbus_view_int(ipcbus_view_get(root,"instance"),&instance)&&
		instance>0,"loop Create returns the instance");
	check(!loop_object_get(path,"Instance",&value)&&
		ipcbus_view_int(value,&number)&&number==instance,
		"the leaf Instance matches the Create answer");
	check(!loop_object_get(path,"Backing",&value)&&
		ipcbus_view_bool(ipcbus_view_get(value,"configured"),&flag)&&flag&&
		ipcbus_view_int(ipcbus_view_get(value,"offset_bytes"),&number)&&
		number==512&&
		ipcbus_view_int(ipcbus_view_get(value,"size_limit_bytes"),
		&number)&&number==2048&&
		ipcbus_view_bool(ipcbus_view_get(value,"read_only"),&flag)&&!flag&&
		ipcbus_view_bool(ipcbus_view_get(value,"autoclear"),&flag)&&!flag&&
		ipcbus_view_int(ipcbus_view_get(value,"logical_block_bytes"),
		&number)&&number==512,
		"loop Backing reports the configured geometry");
	check(!loop_object_get(path,"Info",&info)&&
		ipcbus_view_int(ipcbus_view_get(info,"size_bytes"),&number)&&
		number==2048,"loop Info inherits the block leaf");
	check(!loop_object_get(path,"State",&info)&&
		ipcbus_view_bool(ipcbus_view_get(info,"online"),&flag)&&flag,
		"loop State inherits the block leaf");
	check(!loop_object_get(path,"Device",&value)&&
		!strncmp(ipcbus_view_string(value,NULL),"/kernel/block/loop",
		strlen("/kernel/block/loop")),
		"loop Device names the block object");
	check(!loop_object_get(loop_object_root,"Count",&value)&&
		ipcbus_view_int(value,&count)&&count==count0+1,
		"a configured loop joins the collection");
	check(snprintf(dev,sizeof(dev),"/dev/%s",path+strlen(loop_object_root)+1)<
		(int)sizeof(dev),"name the loop block node");
	check(!file_open(NULL,&opened,dev,FILE_READ),"open the loop block node");
	if(opened){
		check(!file_pread(opened,0,readback,sizeof(readback))&&
			!memcmp(readback,pattern+512,sizeof(readback)),
			"loop I/O starts at the configured offset");
		check(!file_close(opened),"close the loop block node");
	}
	instance_other=instance;
	(void)instance_other;

	files[0]=backing;
	r=loop_object_request(&w,0,LOOP_REQ_BACKING,0,0,0,true,true,false);
	if(!r)r=loop_object_finish(&w,&data,&len);
	if(!r)r=loop_object_call(loop_object_root,"Create",data,len,files,1,
		&len);
	check(!r,"create a loop object with default configuration");
	if(!r){
		root=ipcbus_view_root(reply,len,NULL);
		created=ipcbus_view_string(ipcbus_view_get(root,"path"),NULL);
		if(!created||strlcpy(other,created,sizeof(other))>=sizeof(other))
			other[0]=0;
		check(ipcbus_view_int(ipcbus_view_get(root,"instance"),
			&instance_other)&&instance_other>0,
			"the default loop object has an instance");
		check(!loop_object_get(other,"Backing",&value)&&
			ipcbus_view_int(ipcbus_view_get(value,"offset_bytes"),
			&number)&&!number&&
			ipcbus_view_int(ipcbus_view_get(value,
			"size_limit_bytes"),&number)&&!number&&
			ipcbus_view_bool(ipcbus_view_get(value,"read_only"),&flag)&&
			flag&&
			ipcbus_view_bool(ipcbus_view_get(value,"autoclear"),&flag)&&
			flag&&
			ipcbus_view_bool(ipcbus_view_get(value,"direct_io"),&flag)&&
			!flag,
			"loop defaults are read-only and autoclear");
		r=loop_object_request(&w,instance_other,LOOP_REQ_AC|LOOP_REQ_DIO,
			0,0,0,false,false,false);
		if(!r)r=loop_object_finish(&w,&data,&len);
		if(!r)r=loop_object_call(other,"SetFlags",data,len,NULL,0,&len);
		check(!r,"disable autoclear before deterministic cleanup");
	}
	if(other[0]){
		snprintf(dev,sizeof(dev),"/dev/%s",other+strlen(loop_object_root)+1);
		check(file_open(NULL,&opened,dev,FILE_RW)==EROFS,
			"a read-only loop refuses a writable open");
	}

	r=loop_object_free_leaf(third,sizeof(third),&instance_third);
	check(!r,"find an unused loop leaf");
	if(!r){
		files[0]=backing;
		r=loop_object_request(&w,instance_third,LOOP_REQ_BACKING|
			LOOP_REQ_LIMIT|LOOP_REQ_RO|LOOP_REQ_AC,0,1024,0,
			false,false,false);
		if(!r)r=loop_object_finish(&w,&data,&len);
		if(!r)r=loop_object_call(third,"Configure",data,len,files,1,&len);
		check(!r,"configure an unused loop leaf");
		if(!r&&!loop_object_get(third,"Instance",&value))
			(void)ipcbus_view_int(value,&instance_third);
		files[0]=backing;
		r=loop_object_request(&w,instance_third,LOOP_REQ_BACKING,
			0,0,0,true,true,false);
		if(!r)r=loop_object_finish(&w,&data,&len);
		if(!r)r=loop_object_call(third,"Configure",data,len,files,1,&len);
		check(r==EBUSY,"Configure refuses a configured loop leaf");

		r=loop_object_request(&w,instance_third+1,LOOP_REQ_LIMIT,0,
			1024,0,false,false,false);
		if(!r)r=loop_object_finish(&w,&data,&len);
		if(!r)r=loop_object_call(third,"Resize",data,len,NULL,0,&len);
		check(r==ESTALE,"loop methods reject a stale instance");
		if(!loop_object_get(third,"Instance",&value))
			(void)ipcbus_view_int(value,&instance_third);

		r=loop_object_request(&w,instance_third,LOOP_REQ_LIMIT,0,2048,0,
			false,false,false);
		if(!r)r=loop_object_finish(&w,&data,&len);
		if(!r)r=loop_object_call(third,"Resize",data,len,NULL,0,&len);
		if(r==ESTALE&&!loop_object_get(third,"Instance",&value)&&
			ipcbus_view_int(value,&instance_third)){
			r=loop_object_request(&w,instance_third,LOOP_REQ_LIMIT,0,2048,0,
				false,false,false);
			if(!r)r=loop_object_finish(&w,&data,&len);
			if(!r)r=loop_object_call(third,"Resize",data,len,NULL,0,&len);
		}
		check(!r,"Resize updates the loop size limit");
		check(!loop_object_get(third,"Backing",&value)&&
			ipcbus_view_int(ipcbus_view_get(value,"size_limit_bytes"),
			&number)&&number==2048,
			"loop Backing follows Resize");
		r=loop_object_request(&w,instance_third,LOOP_REQ_LIMIT,0,513,0,
			false,false,false);
		if(!r)r=loop_object_finish(&w,&data,&len);
		if(!r)r=loop_object_call(third,"Resize",data,len,NULL,0,&len);
		if(r==ESTALE&&!loop_object_get(third,"Instance",&value)&&
			ipcbus_view_int(value,&instance_third)){
			r=loop_object_request(&w,instance_third,LOOP_REQ_LIMIT,0,513,0,
				false,false,false);
			if(!r)r=loop_object_finish(&w,&data,&len);
			if(!r)r=loop_object_call(third,"Resize",data,len,NULL,0,&len);
		}
		check(!r,"Resize accepts an unaligned limit");

		r=loop_object_request(&w,instance_third,LOOP_REQ_AC|LOOP_REQ_DIO,
			0,0,0,false,true,false);
		if(!r)r=loop_object_finish(&w,&data,&len);
		if(!r)r=loop_object_call(third,"SetFlags",data,len,NULL,0,&len);
		if(r==ESTALE&&!loop_object_get(third,"Instance",&value)&&
			ipcbus_view_int(value,&instance_third)){
			r=loop_object_request(&w,instance_third,LOOP_REQ_AC|LOOP_REQ_DIO,
				0,0,0,false,true,false);
			if(!r)r=loop_object_finish(&w,&data,&len);
			if(!r)r=loop_object_call(third,"SetFlags",data,len,NULL,0,&len);
		}
		check(!r,"SetFlags updates loop flags");
		check(!loop_object_get(third,"Backing",&value)&&
			ipcbus_view_bool(ipcbus_view_get(value,"autoclear"),&flag)&&
			flag,"loop Backing follows SetFlags");
		r=loop_object_request(&w,instance_third,LOOP_REQ_AC|LOOP_REQ_DIO,
			0,0,0,false,true,true);
		if(!r)r=loop_object_finish(&w,&data,&len);
		if(!r)r=loop_object_call(third,"SetFlags",data,len,NULL,0,&len);
		if(r==ESTALE&&!loop_object_get(third,"Instance",&value)&&
			ipcbus_view_int(value,&instance_third)){
			r=loop_object_request(&w,instance_third,LOOP_REQ_AC|LOOP_REQ_DIO,
				0,0,0,false,true,true);
			if(!r)r=loop_object_finish(&w,&data,&len);
			if(!r)r=loop_object_call(third,"SetFlags",data,len,NULL,0,&len);
		}
		check(!r,"SetFlags enables supported direct I/O");
		check(!loop_object_get(third,"Backing",&value)&&
			ipcbus_view_bool(ipcbus_view_get(value,"direct_io"),&flag)&&flag,
			"SetFlags reports effective direct I/O");
	}

	r=loop_object_request(&w,0,LOOP_REQ_BACKING|LOOP_REQ_OFFSET,
		1,0,0,true,false,false);
	if(!r)r=loop_object_finish(&w,&data,&len);
	files[0]=backing;
	if(!r)r=loop_object_call(loop_object_root,"Create",data,len,files,1,
		&len);
	if(!r){
		root=ipcbus_view_root(reply,len,NULL);
		created=ipcbus_view_string(ipcbus_view_get(root,"path"),NULL);
		int64_t temporary=0;
		char temporary_path[64]={0};
		if(created&&strlcpy(temporary_path,created,sizeof(temporary_path))<sizeof(temporary_path)&&
			ipcbus_view_int(ipcbus_view_get(root,"instance"),&temporary)){
			gendisk*zero=blk_disk_get_by_name(temporary_path+
				strlen(loop_object_root)+1);
			int rescan=zero?blk_rescan_partitions(zero):ENODEV;
			check(rescan!=0,"zero-size loop rescan returns without I/O");
			if(zero)blk_disk_put(zero);
			(void)loop_object_detach_retry(temporary_path,temporary);
		}
	}
	check(!r,"loop Create accepts an unaligned offset");

	r=loop_object_request(&w,0,LOOP_REQ_BACKING|LOOP_REQ_OFFSET,
		16384,0,0,true,false,false);
	if(!r)r=loop_object_finish(&w,&data,&len);
	files[0]=backing;
	if(!r)r=loop_object_call(loop_object_root,"Create",data,len,files,1,
		&len);
	if(!r){
		root=ipcbus_view_root(reply,len,NULL);
		created=ipcbus_view_string(ipcbus_view_get(root,"path"),NULL);
		int64_t temporary=0;
		char temporary_path[64]={0};
		if(created&&strlcpy(temporary_path,created,sizeof(temporary_path))<sizeof(temporary_path)&&
			ipcbus_view_int(ipcbus_view_get(root,"instance"),&temporary))
			(void)loop_object_detach_retry(temporary_path,temporary);
	}
	check(!r,"loop Create accepts an offset beyond the file as an empty device");

	r=loop_object_request(&w,0,LOOP_REQ_BACKING|LOOP_REQ_DIO,
		0,0,0,true,false,true);
	if(!r)r=loop_object_finish(&w,&data,&len);
	files[0]=backing;
	if(!r)r=loop_object_call(loop_object_root,"Create",data,len,files,1,
		&len);
	check(!r,"loop Create enables supported direct I/O");
	if(!r){
		root=ipcbus_view_root(reply,len,NULL);
		created=ipcbus_view_string(ipcbus_view_get(root,"path"),NULL);
		if(created&&ipcbus_view_int(ipcbus_view_get(root,"instance"),&number)){
			check(!loop_object_get(created,"Backing",&value)&&
				ipcbus_view_bool(ipcbus_view_get(value,"direct_io"),&flag)&&flag,
				"direct I/O is reported as effective");
			(void)loop_object_detach_retry(created,number);
		}
	}

	r=loop_object_request(&w,0,LOOP_REQ_BACKING|LOOP_REQ_RO,
		0,0,0,false,false,false);
	if(!r)r=loop_object_finish(&w,&data,&len);
	files[0]=readonly;
	if(!r)r=loop_object_call(loop_object_root,"Create",data,len,files,1,
		&len);
	check(r==EACCES,"loop Create checks the backing file rights");

	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"backing");ipcbus_write_fd(&w,0);
	ipcbus_write_key(&w,"bogus");ipcbus_write_int(&w,1);
	ipcbus_write_map_end(&w);
	r=loop_object_finish(&w,&data,&len);
	files[0]=backing;
	if(!r)r=loop_object_call(loop_object_root,"Create",data,len,files,1,
		&len);
	check(r==EINVAL,"loop Create rejects unknown request keys");

	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"backing");ipcbus_write_int(&w,3);
	ipcbus_write_map_end(&w);
	r=loop_object_finish(&w,&data,&len);
	if(!r)r=loop_object_call(loop_object_root,"Create",data,len,NULL,0,
		&len);
	check(r==EINVAL,"loop Create requires an FD backing value");

	r=loop_object_request(&w,0,LOOP_REQ_BACKING|LOOP_REQ_RO,
		0,0,0,true,false,false);
	if(!r)r=loop_object_finish(&w,&data,&len);
	if(!r)r=file_open(NULL,&opened,dev,FILE_READ);
	if(r)log_error("open non-self loop backing returned %d",r);
	files[0]=opened;
	if(!r){
		r=loop_object_call(loop_object_root,"Create",data,len,files,1,&len);
		if(r)log_error("non-self loop Create method returned %d",r);
	}
	if(opened){file_close(opened);opened=NULL;}
	check(!r,"loop Create permits a non-self loop backing chain");
	if(!r){
		root=ipcbus_view_root(reply,len,NULL);
		created=ipcbus_view_string(ipcbus_view_get(root,"path"),NULL);
		if(created&&ipcbus_view_int(ipcbus_view_get(root,"instance"),&number)){
			snprintf(dev,sizeof(dev),"/dev/%s",created+strlen(loop_object_root)+1);
			check(!file_open(NULL,&opened,dev,FILE_READ)&&
				!file_pread(opened,0,readback,sizeof(readback))&&
				!memcmp(readback,pattern,sizeof(readback)),
				"loop backing chains perform bounded I/O");
			if(opened){file_close(opened);opened=NULL;}
			(void)loop_object_detach_retry(created,number);
		}
	}
	if(opened){
		file_close(opened);
		opened=NULL;
	}
	{
		char cycle_a[64]={0},cycle_b[64]={0};
		char cycle_a_dev[32],cycle_b_dev[32];
		bool made_a=false,made_b=false;
		for(unsigned cycle=0;cycle<2;cycle++){
			char*cycle_path=cycle?cycle_b:cycle_a;
			int64_t*cycle_instance=cycle?&cycle_b_instance:&cycle_a_instance;
			files[0]=backing;
			r=loop_object_request(&w,0,LOOP_REQ_BACKING|LOOP_REQ_RO|
				LOOP_REQ_AC,0,0,0,true,false,false);
			if(!r)r=loop_object_finish(&w,&data,&len);
			if(!r)r=loop_object_call(loop_object_root,"Create",data,len,
				files,1,&len);
			if(!r){
				root=ipcbus_view_root(reply,len,NULL);
				created=ipcbus_view_string(ipcbus_view_get(root,"path"),NULL);
				if(!created||strlcpy(cycle_path,created,64)>=64)r=ENAMETOOLONG;
				if(!r&&!ipcbus_view_int(ipcbus_view_get(root,"instance"),
					cycle_instance))r=EBADMSG;
			}
			check(!r,"create an unbound loop for cycle validation");
			if(r)break;
			if(cycle)made_b=true;
			else made_a=true;
		}
		if(made_a&&made_b){
			(void)loop_object_detach_retry(cycle_a,cycle_a_instance);
			(void)loop_object_detach_retry(cycle_b,cycle_b_instance);
			{
				ipcbus_view instance_view;
				if(!loop_object_get(cycle_a,"Instance",&instance_view))
					(void)ipcbus_view_int(instance_view,&cycle_a_instance);
				if(!loop_object_get(cycle_b,"Instance",&instance_view))
					(void)ipcbus_view_int(instance_view,&cycle_b_instance);
			}
			snprintf(cycle_a_dev,sizeof(cycle_a_dev),"/dev/%s",
				cycle_a+strlen(loop_object_root)+1);
			snprintf(cycle_b_dev,sizeof(cycle_b_dev),"/dev/%s",
				cycle_b+strlen(loop_object_root)+1);
			r=loop_object_request(&w,0,LOOP_REQ_BACKING|LOOP_REQ_RO,
				0,0,0,true,false,false);
			if(!r)r=loop_object_finish(&w,&data,&len);
			if(!r)r=file_open(NULL,&opened,cycle_b_dev,FILE_READ);
			if(r)log_error("open unbound loop backing returned %d",r);
			files[0]=opened;
			if(!r){
				r=loop_object_call(loop_object_root,"Create",data,len,files,1,&len);
				if(r)log_error("unbound loop Create method returned %d",r);
			}
			if(opened){file_close(opened);opened=NULL;}
			check(r==EINVAL,"Create rejects an unbound loop backing before a cycle");
			if(!r){
				root=ipcbus_view_root(reply,len,NULL);
				created=ipcbus_view_string(ipcbus_view_get(root,"path"),NULL);
				if(created)strlcpy(cycle_a,created,sizeof(cycle_a));
				(void)ipcbus_view_int(ipcbus_view_get(root,"instance"),
					&cycle_a_instance);
				snprintf(cycle_a_dev,sizeof(cycle_a_dev),"/dev/%s",
					cycle_a+strlen(loop_object_root)+1);
				r=loop_object_request(&w,cycle_b_instance,LOOP_REQ_BACKING,
					0,0,0,true,false,false);
				if(!r)r=loop_object_finish(&w,&data,&len);
				if(!r)r=file_open(NULL,&opened,cycle_a_dev,FILE_READ);
				files[0]=opened;
				if(!r)r=loop_object_call(cycle_b,"Configure",data,len,
					files,1,&len);
				if(opened){file_close(opened);opened=NULL;}
				check(r==EBADF,"Configure rejects the loop backing cycle");
			}
		}
		if(cycle_a[0]&&loop_object_configured(cycle_a))
			(void)loop_object_detach_retry(cycle_a,cycle_a_instance);
		if(cycle_b[0]&&loop_object_configured(cycle_b))
			(void)loop_object_detach_retry(cycle_b,cycle_b_instance);
	}

	if(third[0]){
		check(!loop_object_detach_retry(third,instance_third),
			"Detach removes a configured loop");
		check(!loop_object_configured(third),
			"a detached loop leaf becomes unconfigured");
		check(ipcbus_kproperty_get(third,"Info",system_value,
			sizeof(system_value),&len,NULL)==ENODEV,
			"a detached loop has no block Info");
		check(!loop_object_get(third,"Device",&value)&&
			ipcbus_view_type(value)==IPCBUS_TYPE_NULL,
			"a detached loop has no device path");
		check(loop_object_detach(third,instance_third)==ENODEV,
			"Detach refuses an unconfigured loop");
	}

	files[0]=backing;
	r=loop_object_request(&w,0,LOOP_REQ_BACKING|LOOP_REQ_LIMIT|
		LOOP_REQ_RO|LOOP_REQ_AC,0,512,0,true,true,false);
	if(!r)r=loop_object_finish(&w,&data,&len);
	if(!r)r=loop_object_call(loop_object_root,"Create",data,len,files,1,
		&len);
	check(!r,"create an autoclear loop");
	if(!r){
		root=ipcbus_view_root(reply,len,NULL);
		created=ipcbus_view_string(ipcbus_view_get(root,"path"),NULL);
		if(!created||strlcpy(fourth,created,sizeof(fourth))>=
			sizeof(fourth))fourth[0]=0;
		check(ipcbus_view_int(ipcbus_view_get(root,"instance"),
			&number),"the autoclear loop has an instance");
	}
	if(fourth[0]){
		snprintf(dev,sizeof(dev),"/dev/%s",
			fourth+strlen(loop_object_root)+1);
		check(!file_open(NULL,&opened,dev,FILE_READ)&&
			!file_close(opened),"use the autoclear loop once");
		int detach_result=loop_object_detach(fourth,number);
		check(detach_result==0||detach_result==EBUSY||detach_result==ENODEV,
			"a racing autoclear and detach has one safe owner");
		selftest_wait_while(loop_object_configured(fourth))
			task_msleep(10);
		check(!loop_object_configured(fourth),
			"the last close detaches an autoclear loop");
	}
	loop_autoclear_scope_test(backing);
	loop_open_reserve_clr_fd_test(backing);
	loop_partition_autoclear_test();
	loop_close_reuse_and_flags_test(backing);
	generic_partition_close_rescan_test();
	loop_hook_atomic_test(backing);
	if(!loop_remove_open_failed)loop_open_detach_test(race_backing);
	loop_detach_rescan_test(race_backing);
	if(unaligned_source){
		files[0]=unaligned_source;
		r=loop_object_request(&w,0,LOOP_REQ_BACKING|LOOP_REQ_PRIVATE,
			0,0,0,false,false,false);
		if(!r)r=loop_object_finish(&w,&data,&len);
		if(!r)r=loop_object_call(loop_object_root,"Create",data,len,files,1,
			&len);
		check(r==EINVAL,"reject an unaligned private-copy source");
		unaligned_source->flags=FILE_READ|FILE_WRITE;
		int write_access=file_write_access_track(unaligned_source);
		check(!write_access,
			"rejected private-copy setup releases the source writer-open guard");
		if(!write_access){
			check(!file_pwrite(unaligned_source,0,pattern,sizeof(pattern)),
				"the source remains writable after rejected setup");
			file_write_access_drop(unaligned_source);
		}
		unaligned_source->flags=FILE_READ;
	}

	if(private_source){
		char invalid_path[64];
		int64_t invalid_instance=0;
		r=loop_object_free_leaf(invalid_path,sizeof(invalid_path),
			&invalid_instance);
		check(!r,"find an unbound loop leaf for private option validation");
		if(!r){
			files[0]=private_source;
			r=loop_object_request(&w,invalid_instance,
				LOOP_REQ_BACKING|LOOP_REQ_PRIVATE|LOOP_REQ_AC,
				0,0,0,false,true,false);
			if(!r)r=loop_object_finish(&w,&data,&len);
			if(!r)r=loop_object_call(invalid_path,"Configure",data,len,
				files,1,&len);
			check(r==EINVAL,
				"private loop Configure rejects autoclear overrides");
			if(!r)(void)loop_object_detach(invalid_path,invalid_instance);
		}
	}

	if(private_source){
		files[0]=private_source;
		r=loop_object_request(&w,0,LOOP_REQ_BACKING|LOOP_REQ_PRIVATE,
			0,0,0,false,false,false);
		if(!r)r=loop_object_finish(&w,&data,&len);
		if(!r)r=loop_object_call(loop_object_root,"Create",data,len,files,1,
			&len);
		check(!r,"create a loop over a sealed private RAM copy");
		if(!r){
			root=ipcbus_view_root(reply,len,NULL);
			created=ipcbus_view_string(ipcbus_view_get(root,"path"),NULL);
			if(created)strlcpy(private_path,created,sizeof(private_path));
			ipcbus_view_int(ipcbus_view_get(root,"instance"),&private_instance);
			check(created&&private_instance>0,"private loop returns its identity");
			loop_test_log_block_lifetime(private_path,
				"private loop after create");
			check(!loop_object_get(private_path,"Backing",&value)&&
				ipcbus_view_bool(ipcbus_view_get(value,"private_copy"),&flag)&&flag&&
				ipcbus_view_int(ipcbus_view_get(value,"offset_bytes"),&number)&&!number&&
				ipcbus_view_int(ipcbus_view_get(value,"size_limit_bytes"),&number)&&!number,
				"private loop publishes fixed full-volume backing geometry");
			if(created&&strlcpy(dev,private_path+strlen(loop_object_root)+1,
				sizeof(dev))<sizeof(dev)){
				char block_path[64];
				snprintf(block_path,sizeof(block_path),"/dev/%s",dev);
				check(!file_open(NULL,&opened,block_path,FILE_RW),
					"private loop accepts writes on its RAM media");
				if(opened){
					uint8_t changed[512],source_read[512];
					memset(changed,0xa5,sizeof(changed));
					private_source->flags=FILE_READ|FILE_WRITE;
					check(!file_pwrite(opened,0,changed,sizeof(changed)),
						"write one sector to the private loop");
					check(!file_fsync(opened,0,INT64_MAX,false),
						"flush a private loop write before closing its handle");
					file_close(opened),opened=NULL;
					check(!file_pread(private_source,0,source_read,sizeof(source_read))&&
						!memcmp(source_read,pattern,sizeof(source_read)),
						"private loop writes never reach the source file");
					private_source->flags=FILE_READ;
				}
			}
			loop_test_log_block_lifetime(private_path,
				"private loop after write handle close");
		}
		if(private_path[0]&&private_instance>0){
			r=loop_object_detach(private_path,private_instance);
			if(r){
				log_error("private loop detach returned %d",r);
				loop_test_log_block_busy(private_path,
					"private loop detach");
			}
			check(!r,"detach the private loop copy");
		}
	}

	if(path[0]&&instance>0&&loop_object_configured(path))
		(void)loop_object_detach_retry(path,instance);
	if(other[0]&&instance_other>0&&loop_object_configured(other))
		(void)loop_object_detach_retry(other,instance_other);
	/* The remove/open race is the final lifecycle check in this round. */
	loop_open_remove_state_test(race_backing);
	loop_control_remove_configure_test(race_backing);
	check(!loop_object_get(loop_object_root,"Count",&value)&&
		ipcbus_view_int(value,&count)&&count==count0,
		"detaching every test loop restores the collection count");
	loop_sysfs_remove_race_test(race_backing);
out:
	if(race_backing)file_unref(race_backing);
	if(readonly)file_unref(readonly);
	if(private_source)file_unref(private_source);
	if(unaligned_source)file_unref(unaligned_source);
	if(backing)file_unref(backing);
}

static const char*const mtd_object_root="/kernel/mtd";

static void ipcbus_mtd_object_tests(void){
	static unsigned serial;
	static uint8_t memory[4096],read_only_memory[512];
	uint8_t pattern[16]={1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16};
	ipcbus_writer w;
	ipcbus_view root;
	const void*data;
	const char*session_path,*part_path,*text;
	const void*flags;
	mtd_info*mtd=NULL,*read_only=NULL;
	char name[64],ro_name[64],path[128],ro_path[128],part[64],dev[128];
	char session[256],ro_session[256],owned_session[256];
	int64_t count0,count,number,instance;
	bool flag;
	size_t len,flags_len;
	int r;

	snprintf(name,sizeof(name),"ipcbus-mtd-test-%u",serial);
	snprintf(ro_name,sizeof(ro_name),"ipcbus-mtd-ro-%u",serial++);
	memset(memory,0xff,sizeof(memory));
	memset(read_only_memory,0xff,sizeof(read_only_memory));
	mtd=zalloc(sizeof(*mtd));
	read_only=zalloc(sizeof(*read_only));
	check(mtd&&read_only,"allocate synthetic MTD devices");
	if(!mtd||!read_only)goto out;
	check(!mtd_ram_register(mtd,name,memory,sizeof(memory),64),
		"register a writable RAM MTD");
	check(!mtd_ram_register(read_only,ro_name,read_only_memory,
		sizeof(read_only_memory),64),"register a second RAM MTD");
	if(!mtd->registered||!read_only->registered)goto out;
	read_only->flags&=~MTD_WRITEABLE;
	mtd->oobsize=4;
	if(kobject_bus_path(path,sizeof(path),mtd_object_root,name)||
	   kobject_bus_path(ro_path,sizeof(ro_path),mtd_object_root,ro_name))
		goto out;
	check(!loop_object_get(mtd_object_root,"Count",&root)&&
		ipcbus_view_int(root,&count0)&&count0>=2,
		"MTD root reports its collection count");
	check(!loop_object_get(mtd_object_root,"Capabilities",&root)&&
		ipcbus_view_type(root)==IPCBUS_TYPE_MAP,
		"MTD root publishes capabilities");
	check(!loop_object_get(path,"Info",&root)&&
		(text=ipcbus_view_string(ipcbus_view_get(root,"name"),NULL))&&
		!strcmp(text,name)&&
		(text=ipcbus_view_string(ipcbus_view_get(root,"type"),NULL))&&
		!strcmp(text,"nor")&&
		ipcbus_view_int(ipcbus_view_get(root,"size_bytes"),&number)&&
		number==(int64_t)sizeof(memory)&&
		ipcbus_view_int(ipcbus_view_get(root,"erase_bytes"),&number)&&
		number==64&&
		ipcbus_view_int(ipcbus_view_get(root,"oob_bytes"),&number)&&number==4&&
		ipcbus_view_bool(ipcbus_view_get(root,"writable"),&flag)&&flag&&
		(flags=ipcbus_view_blob(ipcbus_view_get(root,"flags"),&flags_len))&&
		flags_len==8,"MTD Info describes the RAM device");
	check(!loop_object_get(path,"Regions",&root)&&
		ipcbus_view_int(ipcbus_view_get(root,"count"),&number)&&number==1,
		"MTD Regions summary reports one erase region");
	check(!loop_object_get(path,"Ecc",&root)&&
		ipcbus_view_int(ipcbus_view_get(root,"corrected"),&number)&&number==0&&
		ipcbus_view_int(ipcbus_view_get(root,"failed"),&number)&&number==0,
		"MTD Ecc summary is available");
	check(!loop_object_get(path,"Partitions",&root)&&
		ipcbus_view_int(ipcbus_view_get(root,"count"),&number)&&number==0,
		"a fresh MTD has no partitions");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w, "mode"); ipcbus_write_string(&w, "invalid");
	ipcbus_write_map_end(&w);
	r = ipcbus_writer_finish(&w, &data, &len);
	if (check(!r, "encode MTD capability request"))
		check(identity_method_ctx_caps(0, 1ULL<<NS_CAP_IPC_OWNER, path,
			"Open", data, len, NULL, 0, NULL, &flags_len) == EACCES,
			"raw MTD Open requires CAP_SYS_ADMIN");
	ipcbus_writer_fini(&w);
	ipcbus_writer_init(&w, NULL, 0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"read_only");ipcbus_write_bool(&w,false);
	ipcbus_write_map_end(&w);
	check(!loop_object_finish(&w,&data,&len)&&
		loop_object_call_bus(path,"Open",data,len,1000,42,&len)==EACCES,
		"an unprivileged uid cannot open a raw MTD session");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"read_only");ipcbus_write_bool(&w,false);
	ipcbus_write_map_end(&w);
	check(!loop_object_finish(&w,&data,&len)&&
		!loop_object_call_bus(path,"Open",data,len,0,42,&len),
		"root opens a raw MTD session on its own bus");
	root=ipcbus_view_root(reply,reply_len,NULL);
	session_path=ipcbus_view_string(ipcbus_view_get(root,"path"),NULL);
	check(session_path&&strlcpy(owned_session,session_path,
		sizeof(owned_session))<sizeof(owned_session),
		"the owner-bus MTD session has a path");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"offset_bytes");ipcbus_write_int(&w,0);
	ipcbus_write_key(&w,"length");ipcbus_write_int(&w,1);
	ipcbus_write_map_end(&w);
	check(!loop_object_finish(&w,&data,&len)&&
		loop_object_call_bus(owned_session,"Read",data,len,0,43,&len)==EACCES,
		"another bus cannot use an MTD session even with the same uid");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_map_end(&w);
	check(!loop_object_finish(&w,&data,&len)&&
		loop_object_call_bus(owned_session,"Close",data,len,0,43,&len)==EACCES&&
		loop_object_call_bus(owned_session,"Close",data,len,0,42,&len)==0,
		"only the opening bus can close its MTD session");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"read_only");ipcbus_write_bool(&w,true);
	ipcbus_write_map_end(&w);
	check(!loop_object_finish(&w,&data,&len)&&
		!loop_object_call(path,"Open",data,len,NULL,0,&len),
		"open a read-only MTD session");
	root=ipcbus_view_root(reply,len,NULL);
	session_path=ipcbus_view_string(ipcbus_view_get(root,"path"),NULL);
	check(session_path,"MTD Open returns a session path");
	{
		ipcbus_view iv=ipcbus_view_get(root,"instance");
		if(!ipcbus_view_int(iv,&instance))
			log_error("mtd open instance type %d count %zu",
				(int)ipcbus_view_type(iv),ipcbus_view_count(root));
	}
	check(instance>0,"MTD Open returns a session instance");
	if(!session_path)goto out;
	strlcpy(session,session_path,sizeof(session));
	check(!loop_object_get(session,"Device",&root)&&
		(text=ipcbus_view_string(root,NULL))&&!strcmp(text,path),
		"MTD session names its device");
	check(!loop_object_get(session,"Mode",&root)&&
		(text=ipcbus_view_string(root,NULL))&&!strcmp(text,"normal"),
		"MTD session reports normal mode");
	check(!loop_object_get(session,"ReadOnly",&root)&&
		ipcbus_view_bool(root,&flag)&&flag,
		"MTD session reports its read-only right");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"offset_bytes");ipcbus_write_int(&w,0);
	ipcbus_write_key(&w,"length");ipcbus_write_int(&w,sizeof(pattern));
	ipcbus_write_map_end(&w);
	check(!loop_object_finish(&w,&data,&len)&&
		!loop_object_call(session,"Read",data,len,NULL,0,&len)&&
		(root=ipcbus_view_root(reply,len,NULL)).at&&
		ipcbus_view_blob(ipcbus_view_get(root,"data"),&flags_len)&&
		flags_len==sizeof(pattern)&&
		ipcbus_view_int(ipcbus_view_get(root,"completed_bytes"),&number)&&
		number==(int64_t)sizeof(pattern)&&
		ipcbus_view_int(ipcbus_view_get(root,"ecc_status"),&number)&&number==0,
		"MTD session Read returns data and completion metadata");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"offset_bytes");ipcbus_write_int(&w,0);
	ipcbus_write_key(&w,"data");ipcbus_write_blob(&w,pattern,sizeof(pattern));
	ipcbus_write_map_end(&w);
	check(!loop_object_finish(&w,&data,&len)&&
		loop_object_call(session,"Write",data,len,NULL,0,&len)==EROFS,
		"a read-only MTD session refuses Write with EROFS");
	loop_object_get(session,"Device",&root);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_map_end(&w);
	check(!loop_object_finish(&w,&data,&len)&&
		!loop_object_call(session,"Close",data,len,NULL,0,&len),
		"close an MTD session");
	memset(session,0,sizeof(session));
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"mode");ipcbus_write_string(&w,"raw");
	ipcbus_write_map_end(&w);
	check(!loop_object_finish(&w,&data,&len)&&
		loop_object_call(path,"Open",data,len,NULL,0,&len)==EOPNOTSUPP,
		"MTD Open rejects an unsupported mode");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"read_only");ipcbus_write_bool(&w,false);
	ipcbus_write_map_end(&w);
	check(!loop_object_finish(&w,&data,&len)&&
		loop_object_call(ro_path,"Open",data,len,NULL,0,&len)==EACCES,
		"a writable MTD session is denied on read-only media");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"read_only");ipcbus_write_bool(&w,false);
	ipcbus_write_map_end(&w);
	check(!loop_object_finish(&w,&data,&len)&&
		!loop_object_call(path,"Open",data,len,NULL,0,&len),
		"open a writable MTD session");
	root=ipcbus_view_root(reply,len,NULL);
	session_path=ipcbus_view_string(ipcbus_view_get(root,"path"),NULL);
	if(!session_path)goto out;
	strlcpy(session,session_path,sizeof(session));
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"offset_bytes");ipcbus_write_int(&w,64);
	ipcbus_write_key(&w,"data");ipcbus_write_blob(&w,pattern,sizeof(pattern));
	ipcbus_write_map_end(&w);
	check(!loop_object_finish(&w,&data,&len)&&
		!loop_object_call(session,"Write",data,len,NULL,0,&len)&&
		!memcmp(memory+64,pattern,sizeof(pattern)),
		"MTD Write programs the RAM device");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"offset_bytes");ipcbus_write_int(&w,64);
	ipcbus_write_key(&w,"length");ipcbus_write_int(&w,sizeof(pattern));
	ipcbus_write_map_end(&w);
	check(!loop_object_finish(&w,&data,&len)&&
		!loop_object_call(session,"Read",data,len,NULL,0,&len)&&
		(root=ipcbus_view_root(reply,len,NULL)).at&&
		(data=ipcbus_view_blob(ipcbus_view_get(root,"data"),&len))&&
		len==sizeof(pattern)&&!memcmp(data,pattern,sizeof(pattern)),
		"MTD Read returns the programmed bytes");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"offset_bytes");ipcbus_write_int(&w,64);
	ipcbus_write_key(&w,"length");ipcbus_write_int(&w,64);
	ipcbus_write_map_end(&w);
	check(!loop_object_finish(&w,&data,&len)&&
		!loop_object_call(session,"Erase",data,len,NULL,0,&len)&&
		memory[64]==0xff,"MTD Erase restores erased bytes");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"offset_bytes");ipcbus_write_int(&w,1);
	ipcbus_write_key(&w,"length");ipcbus_write_int(&w,64);
	ipcbus_write_map_end(&w);
	check(!loop_object_finish(&w,&data,&len)&&
		loop_object_call(session,"Erase",data,len,NULL,0,&len)==EINVAL,
		"MTD Erase rejects unaligned ranges");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"offset_bytes");ipcbus_write_int(&w,0);
	ipcbus_write_key(&w,"bogus");ipcbus_write_int(&w,1);
	ipcbus_write_map_end(&w);
	check(!loop_object_finish(&w,&data,&len)&&
		loop_object_call(session,"Erase",data,len,NULL,0,&len)==EINVAL,
		"MTD Erase rejects a malformed request");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"offset_bytes");ipcbus_write_int(&w,sizeof(memory));
	ipcbus_write_key(&w,"length");ipcbus_write_int(&w,1);
	ipcbus_write_map_end(&w);
	r=loop_object_finish(&w,&data,&len);
	if(!r)r=loop_object_call(session,"Read",data,len,NULL,0,&len);
	if(r!=ERANGE)log_error("mtd out-of-range Read returned %d",r);
	check(r==ERANGE,"MTD Read rejects out-of-range access");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"offset_bytes");ipcbus_write_int(&w,0);
	ipcbus_write_key(&w,"length");ipcbus_write_int(&w,1);
	ipcbus_write_key(&w,"oob_length");ipcbus_write_int(&w,1);
	ipcbus_write_map_end(&w);
	r=loop_object_finish(&w,&data,&len);
	if(!r)r=loop_object_call(session,"Read",data,len,NULL,0,&len);
	if(r!=EOPNOTSUPP)log_error("mtd OOB Read returned %d",r);
	check(r==EOPNOTSUPP,"MTD Read reports missing OOB support");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"offset_bytes");ipcbus_write_int(&w,0);
	ipcbus_write_map_end(&w);
	check(!loop_object_finish(&w,&data,&len)&&
		!loop_object_call(session,"BadBlock",data,len,NULL,0,&len)&&
		ipcbus_view_bool(ipcbus_view_root(reply,len,NULL),&flag)&&!flag,
		"MTD BadBlock reports a good block when the backend has no table");
	check(!loop_object_finish(&w,&data,&len)&&
		loop_object_call(session,"MarkBad",data,len,NULL,0,&len)==EOPNOTSUPP,
		"MTD MarkBad reports missing backend support");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"offset_bytes");ipcbus_write_int(&w,0);
	ipcbus_write_key(&w,"length");ipcbus_write_int(&w,64);
	ipcbus_write_key(&w,"locked");ipcbus_write_bool(&w,true);
	ipcbus_write_map_end(&w);
	check(!loop_object_finish(&w,&data,&len)&&
		loop_object_call(session,"Lock",data,len,NULL,0,&len)==EOPNOTSUPP,
		"MTD Lock reports missing core support");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_map_end(&w);
	check(!loop_object_finish(&w,&data,&len)&&
		loop_object_call(session,"Sync",data,len,NULL,0,&len)==EOPNOTSUPP,
		"MTD Sync reports missing core support");
	snprintf(part,sizeof(part),"%s-part",name);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"offset_bytes");ipcbus_write_int(&w,128);
	ipcbus_write_key(&w,"size_bytes");ipcbus_write_int(&w,128);
	ipcbus_write_key(&w,"name");ipcbus_write_string(&w,part);
	ipcbus_write_map_end(&w);
	check(!loop_object_finish(&w,&data,&len)&&
		!loop_object_call(path,"AddPartition",data,len,NULL,0,&len),
		"MTD AddPartition creates a child device");
	check(kobject_bus_path(dev,sizeof(dev),mtd_object_root,part)==0&&
		!loop_object_get(path,"Partitions",&root)&&
		ipcbus_view_int(ipcbus_view_get(root,"count"),&number)&&number==1&&
		!loop_object_get(dev,"Info",&root)&&
		ipcbus_view_int(ipcbus_view_get(root,"size_bytes"),&number)&&
		number==128,"MTD Partitions summary and child leaf agree");
	check(!loop_object_finish(&w,&data,&len)&&
		loop_object_call(path,"AddPartition",data,len,NULL,0,&len)==EEXIST,
		"MTD AddPartition rejects overlapping partitions");
	part_path=dev;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"device");ipcbus_write_string(&w,part_path);
	ipcbus_write_map_end(&w);
	check(!loop_object_finish(&w,&data,&len)&&
		!loop_object_call(path,"RemovePartition",data,len,NULL,0,&len),
		"MTD RemovePartition deletes the child device");
	check(!loop_object_get(path,"Partitions",&root)&&
		ipcbus_view_int(ipcbus_view_get(root,"count"),&number)&&number==0&&
		ipcbus_kproperty_get(part_path,"Info",system_value,
		sizeof(system_value),&len,NULL)==ENOENT,
		"removed MTD partition disappears from the collection");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_map_end(&w);
	check(!loop_object_finish(&w,&data,&len)&&
		!loop_object_call(session,"Close",data,len,NULL,0,&len),
		"close the writable MTD session");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"offset_bytes");ipcbus_write_int(&w,0);
	ipcbus_write_key(&w,"length");ipcbus_write_int(&w,1);
	ipcbus_write_map_end(&w);
	r=loop_object_finish(&w,&data,&len)?0:
		loop_object_call(session,"Read",data,len,NULL,0,&len);
	check(r==ENOENT||r==ESTALE,"a closed MTD session no longer serves Read");
	(void)ro_session;(void)instance;(void)count0;(void)count;(void)text;
out:
	selftest_wait_while((mtd&&mtd->users)||(read_only&&read_only->users))
		task_msleep(10);
	if(mtd&&mtd->registered)(void)mtd_unregister(mtd);
	if(read_only&&read_only->registered)(void)mtd_unregister(read_only);
	if(mtd){free(mtd->priv);free(mtd);}
	if(read_only){free(read_only->priv);free(read_only);}
}

static int ipcbus_loop_objects_selftest(void){
	passed=failed=0;
	block_objects_test_pause(true);
	ipcbus_loop_object_tests();
	block_objects_test_pause(false);
	block_objects_flush();
	log_info("IPCBUS loop object self test done: %u passed, %u failed",
		passed,failed);
	return failed?-1:0;
}

REGISTER_DRIVER_SELFTEST(ipcbus_loop_objects,"ipcbus-loop",
	"IPCBUS loop device configuration objects",
	ipcbus_loop_objects_selftest,SELFTEST_DEFAULT);

static int ipcbus_mtd_objects_selftest(void){
	passed=failed=0;
	ipcbus_mtd_object_tests();
	log_info("IPCBUS MTD object self test done: %u passed, %u failed",
		passed,failed);
	return failed?-1:0;
}

REGISTER_DRIVER_SELFTEST(ipcbus_mtd_objects,"ipcbus-mtd",
	"IPCBUS MTD device, partition and raw IO objects",
	ipcbus_mtd_objects_selftest,SELFTEST_DEFAULT);

static const char*const usb_object_root="/kernel/usb/device";
static unsigned usb_object_binds,usb_object_disconnects;

static int usb_object_probe(usb_interface*interface,const usb_device_id*id){
	(void)interface;(void)id;
	usb_object_binds++;
	return 0;
}

static void usb_object_disconnect(usb_interface*interface){
	(void)interface;
	usb_object_disconnects++;
}

static const usb_device_id usb_object_ids[]={
	{USB_INTERFACE_INFO(USB_CLASS_VENDOR_SPEC,0,0)},
	{},
};

static usb_driver usb_object_driver={
	.name="ipcbus-usb-test",
	.id_table=usb_object_ids,
	.probe=usb_object_probe,
	.disconnect=usb_object_disconnect,
};

static int usb_object_path(usb_device*udev,char*out,size_t size){
	char id[16];
	snprintf(id,sizeof(id),"%x",udev->model_id);
	return kobject_bus_path(out,size,usb_object_root,id);
}

static int usb_object_empty_call(const char*path,const char*name){
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_map_end(&w);
	if(!(r=loop_object_finish(&w,&data,&len)))
		r=loop_object_call(path,name,data,len,NULL,0,&len);
	return r;
}

static int usb_object_interface_call(const char*path,const char*name,
	int64_t interface){
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"interface");ipcbus_write_int(&w,interface);
	ipcbus_write_map_end(&w);
	if(!(r=loop_object_finish(&w,&data,&len)))
		r=loop_object_call(path,name,data,len,NULL,0,&len);
	return r;
}

static int usb_object_set_configuration(const char*path,int64_t value){
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"value");ipcbus_write_int(&w,value);
	ipcbus_write_map_end(&w);
	if(!(r=loop_object_finish(&w,&data,&len)))
		r=loop_object_call(path,"SetConfiguration",data,len,NULL,0,&len);
	return r;
}

static int usb_object_disconnect_claim(const char*path,int64_t interface,
	const char*mode,const char*driver,char*created,size_t size){
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"interface");ipcbus_write_int(&w,interface);
	if(mode){ipcbus_write_key(&w,"filter_mode");ipcbus_write_string(&w,mode);}
	if(driver){ipcbus_write_key(&w,"driver_filter");ipcbus_write_string(&w,driver);}
	ipcbus_write_map_end(&w);
	if(!(r=loop_object_finish(&w,&data,&len)))
		r=loop_object_call(path,"DisconnectClaim",data,len,NULL,0,&len);
	if(!r&&created){
		ipcbus_view root=ipcbus_view_root(reply,reply_len,NULL);
		const char*value=ipcbus_view_string(ipcbus_view_get(root,"path"),NULL);
		if(value)strlcpy(created,value,size);
	}
	return r;
}

static int usb_object_transfer(const char*path,int64_t endpoint,
	size_t length,int64_t timeout){
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"endpoint");ipcbus_write_int(&w,endpoint);
	ipcbus_write_key(&w,"length");ipcbus_write_int(&w,length);
	ipcbus_write_key(&w,"timeout_ms");ipcbus_write_int(&w,timeout);
	ipcbus_write_map_end(&w);
	if(!(r=loop_object_finish(&w,&data,&len)))
		r=loop_object_call(path,"Transfer",data,len,NULL,0,&len);
	return r;
}

static int usb_object_endpoint_call(const char*path,const char*name,
	int64_t endpoint){
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"endpoint");ipcbus_write_int(&w,endpoint);
	ipcbus_write_map_end(&w);
	if(!(r=loop_object_finish(&w,&data,&len)))
		r=loop_object_call(path,name,data,len,NULL,0,&len);
	return r;
}

static int usb_object_alt_call(const char*path,int64_t value){
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"value");ipcbus_write_int(&w,value);
	ipcbus_write_map_end(&w);
	if(!(r=loop_object_finish(&w,&data,&len)))
		r=loop_object_call(path,"SetAlternate",data,len,NULL,0,&len);
	return r;
}

static int usb_object_control_device(const char*path,int64_t request_type,
	int64_t request,int64_t value,int64_t index,size_t length){
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"request_type");ipcbus_write_int(&w,request_type);
	ipcbus_write_key(&w,"request");ipcbus_write_int(&w,request);
	ipcbus_write_key(&w,"value");ipcbus_write_int(&w,value);
	ipcbus_write_key(&w,"index");ipcbus_write_int(&w,index);
	ipcbus_write_key(&w,"length");ipcbus_write_int(&w,length);
	ipcbus_write_key(&w,"timeout_ms");ipcbus_write_int(&w,1000);
	ipcbus_write_map_end(&w);
	if(!(r=loop_object_finish(&w,&data,&len)))
		r=loop_object_call(path,"Control",data,len,NULL,0,&len);
	return r;
}

static bool usb_object_array_has_int(ipcbus_view array,int64_t value){
	int64_t got;
	for(size_t i=0;i<ipcbus_view_count(array);i++)
		if(ipcbus_view_int(ipcbus_view_at(array,i),&got)&&got==value)
			return true;
	return false;
}

static const char*usb_object_interface_driver(ipcbus_view interfaces,
	int64_t number){
	int64_t got;
	for(size_t i=0;i<ipcbus_view_count(interfaces);i++){
		ipcbus_view row=ipcbus_view_at(interfaces,i);
		if(ipcbus_view_int(ipcbus_view_get(row,"number"),&got)&&got==number)
			return ipcbus_view_string(ipcbus_view_get(row,"driver"),NULL);
	}
	return NULL;
}

static bool usb_object_blob_contains(const uint8_t*data,size_t length,
	const void*needle,size_t needle_length){
	if(!needle_length||needle_length>length)return false;
	for(size_t i=0;i+needle_length<=length;i++)
		if(!memcmp(data+i,needle,needle_length))return true;
	return false;
}

static int usb_object_session(const char*path,char*out,size_t size){
	int r=usb_object_interface_call(path,"ClaimInterface",1);
	ipcbus_view root;
	const char*created;
	if(r)return r;
	root=ipcbus_view_root(reply,reply_len,NULL);
	if(!(created=ipcbus_view_string(ipcbus_view_get(root,"path"),NULL)))
		return EBADMSG;
	if(strlcpy(out,created,size)>=size)return ENAMETOOLONG;
	return 0;
}

static int usb_object_session_bus(const char*path,uint64_t bus,
	char*out,size_t size){
	ipcbus_writer w;
	const void*data;
	size_t len=0;
	const char*created;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"interface");ipcbus_write_int(&w,1);
	ipcbus_write_map_end(&w);
	if((r=loop_object_finish(&w,&data,&len)))return r;
	if((r=loop_object_call_bus(path,"ClaimInterface",data,len,0,bus,&len)))
		return r;
	created=ipcbus_view_string(ipcbus_view_get(
		ipcbus_view_root(reply,reply_len,NULL),"path"),NULL);
	if(!created)return EBADMSG;
	return strlcpy(out,created,size)>=size?ENAMETOOLONG:0;
}

static void ipcbus_usb_object_tests(void){
	usb_test_state state;
	usb_device*udev=NULL;
	char path[256]={0},session[256]={0},second[256]={0};
	ipcbus_view root,info,state_view,interfaces;
	const uint8_t*blob=NULL;
	size_t blob_length=0,data_length=0,len=0,reply_length=0;
	ipcbus_writer w;
	const void*data;
	int64_t number,status;
	bool flag,snapshot_ok=false;
	int r;
	memzero(&state,sizeof(state));
	usb_object_binds=usb_object_disconnects=0;
	strlcpy(state.hcd.bus.name,"ipcbus-usb-test",sizeof(state.hcd.bus.name));
	state.hcd.bus.busnum=-1,state.hcd.ops=&test_hcd_ops,state.hcd.data=&state;
	state.string_langid=0x0409;
	if(!check(!usb_register_hcd(&state.hcd),"register the synthetic USB host"))
		return;
	if(!check(!usb_register_driver(&usb_object_driver),
	   "register the synthetic USB interface driver"))goto out;
	if(!check(!usb_enumerate_device(&state.hcd,NULL,1,USB_SPEED_FULL,&udev)&&
	   udev&&udev->registered,"enumerate the synthetic USB device"))goto out;
	if(!check(udev->model_id&&!usb_object_path(udev,path,sizeof(path)),
	   "assign a stable USB device model ID and object path"))goto out;

	{
		static const char *const methods[] = {"Reset", "SetConfiguration",
			"ClaimInterface", "DisconnectClaim", "DisconnectDriver", "ConnectDriver"};
		size_t response_length;

		for (size_t index = 0; index < ARRAY_SIZE(methods); index++)
			check(identity_method_ctx_caps(0, 1ULL<<NS_CAP_IPC_OWNER,
				path, methods[index], NULL, 0, NULL, 0, NULL, &response_length) == EACCES,
				"USB control requires CAP_SYS_ADMIN");
	}
	check(usb_object_binds==1,"bind the interface driver before publication");
	check(!loop_object_get(path,"Info",&info)&&
		ipcbus_view_int(ipcbus_view_get(info,"vendor_id"),&number)&&number==0x1234&&
		ipcbus_view_int(ipcbus_view_get(info,"product_id"),&number)&&number==0x5678&&
		ipcbus_view_int(ipcbus_view_get(info,"bcd_device"),&number)&&number==0x0100&&
		ipcbus_view_int(ipcbus_view_get(info,"speed_mbps"),&number)&&number==12&&
		ipcbus_view_int(ipcbus_view_get(info,"bus_number"),&number)&&
		number==state.hcd.bus.busnum&&
		ipcbus_view_int(ipcbus_view_get(info,"device_number"),&number)&&
		number==udev->address,"USB Info reports identity, speed and topology");
	interfaces=ipcbus_view_get(info,"interfaces");
	check(ipcbus_view_string(ipcbus_view_get(info,"manufacturer"),NULL)&&
		!strcmp(ipcbus_view_string(ipcbus_view_get(info,"manufacturer"),NULL),
		"Vendor")&&
		!strcmp(ipcbus_view_string(ipcbus_view_get(info,"product"),NULL),
		"Storage")&&
		!strcmp(ipcbus_view_string(ipcbus_view_get(info,"serial"),NULL),
		"NONENGLISH"),"USB Info follows descriptor strings");
	check(usb_object_interface_driver(interfaces,0)&&
		!strcmp(usb_object_interface_driver(interfaces,0),"ipcbus-usb-test")&&
		!usb_object_interface_driver(interfaces,1),
		"USB Info exposes interface-driver links");
	check(!loop_object_get(path,"State",&state_view)&&
		ipcbus_view_int(ipcbus_view_get(state_view,"configuration"),&number)&&number==1&&
		ipcbus_view_bool(ipcbus_view_get(state_view,"authorized"),&flag)&&flag&&
		ipcbus_view_bool(ipcbus_view_get(state_view,"suspended"),&flag)&&!flag&&
		usb_object_array_has_int(ipcbus_view_get(state_view,"bound_interfaces"),0),
		"USB State reports configuration, authorization and bound interfaces");
	check(!loop_object_get(path,"Descriptors",&root)&&
		ipcbus_view_int(ipcbus_view_get(root,"configurations"),&number)==0,
		"USB Descriptors summary lists configurations");
	r=usb_object_empty_call(path,"Snapshot");
	if(r)log_error("usb snapshot call: %d",r);
	if(!r&&
	   (blob=ipcbus_view_blob(ipcbus_view_root(reply,reply_len,NULL),
	   &blob_length))){
		snapshot_ok=blob_length>=sizeof(test_device_descriptor)+
			sizeof(test_config_descriptor)&&
			usb_object_blob_contains(blob,blob_length,test_device_descriptor,
			sizeof(test_device_descriptor))&&
			usb_object_blob_contains(blob,blob_length,test_config_descriptor,
			sizeof(test_config_descriptor));
	}
	check(snapshot_ok,
		"USB Snapshot retains raw device and configuration descriptors");
	check(usb_object_interface_call(path,"ClaimInterface",0)==EBUSY,
		"ClaimInterface refuses an interface with a bound driver");
	check(usb_object_empty_call(path,"Reset")==EBUSY,
		"Reset refuses a device with a bound driver");
	check(!usb_object_interface_call(path,"DisconnectDriver",0)&&
		usb_object_disconnects==1,"DisconnectDriver detaches the interface driver");
	number=(int64_t)state.resets;
	r=usb_object_empty_call(path,"Reset");
	check(!r&&state.resets==(unsigned)number+1,
		"Reset reaches the host controller without conflicting owners");
	check(!usb_object_set_configuration(path,0)&&
		!loop_object_get(path,"State",&state_view)&&
		ipcbus_view_int(ipcbus_view_get(state_view,"configuration"),&number)&&
		number==0,"SetConfiguration clears the active configuration");
	check(!usb_object_set_configuration(path,1)&&
		!loop_object_get(path,"State",&state_view)&&
		ipcbus_view_int(ipcbus_view_get(state_view,"configuration"),&number)&&
		number==1,"SetConfiguration restores the active configuration");
	check(!usb_object_interface_call(path,"ConnectDriver",0)&&
		usb_object_binds==2,"ConnectDriver rebinds the matched interface driver");
	r=usb_object_session(path,session,sizeof(session));
	if(!check(!r,"ClaimInterface creates an interface session"))goto out;
	check(!loop_object_get(session,"State",&root)&&
		ipcbus_view_int(ipcbus_view_get(root,"interface"),&number)&&number==1&&
		ipcbus_view_int(ipcbus_view_get(root,"alternate"),&number)&&number==0&&
		ipcbus_view_bool(ipcbus_view_get(root,"claimed"),&flag)&&flag,
		"USB session State reports interface, alternate and claim");
	check(!usb_object_transfer(session,0x82,8,1000)&&
		(root=ipcbus_view_root(reply,reply_len,NULL),1)&&
		ipcbus_view_int(ipcbus_view_get(root,"actual_length"),&number)&&number==3&&
		ipcbus_view_int(ipcbus_view_get(root,"status"),&number)&&number==0&&
		ipcbus_view_blob(ipcbus_view_get(root,"data"),&data_length)&&
		data_length==3,
		"USB Transfer returns interrupt data and status");
	check(usb_object_transfer(session,0x81,8,1000)==EACCES,
		"USB Transfer rejects an endpoint on another interface");
	check(usb_object_transfer(session,0x8f,8,1000)==ENOENT,
		"USB Transfer rejects an unknown endpoint");
	check(usb_object_transfer(session,0x99,8,1000)==EINVAL,
		"USB Transfer rejects a malformed endpoint address");
	check(usb_object_transfer(session,0x82,17U*1024U*1024U,1000)==ERANGE,
		"USB Transfer rejects an unbounded length");
	state.next_status=-ETIMEDOUT;
	check(!usb_object_transfer(session,0x82,8,1000)&&
		ipcbus_view_int(ipcbus_view_get(ipcbus_view_root(reply,reply_len,NULL),
		"status"),&status)&&status==-ETIMEDOUT,
		"USB Transfer reports the host controller timeout status");
	check(!usb_object_control_device(session,
		USB_DIR_IN|USB_TYPE_STANDARD|USB_RECIP_DEVICE,USB_REQ_GET_DESCRIPTOR,
		USB_DT_DEVICE<<8,0,sizeof(test_device_descriptor))&&
		ipcbus_view_int(ipcbus_view_get(ipcbus_view_root(reply,reply_len,NULL),
		"actual_length"),&number)&&number==sizeof(test_device_descriptor),
		"USB Control returns a standard descriptor");
	check(usb_object_control_device(session,
		USB_DIR_OUT|USB_TYPE_STANDARD|USB_RECIP_DEVICE,
		USB_REQ_SET_CONFIGURATION,1,0,0)==EACCES,
		"USB Control cannot bypass Admin configuration changes");
	check(usb_object_control_device(session,
		USB_DIR_IN|USB_TYPE_VENDOR|USB_RECIP_INTERFACE,1,0,0,1)==EACCES,
		"USB Control rejects an interface it does not own");
	number=state.clear_halts;
	check(!usb_object_endpoint_call(session,"ClearHalt",0x82)&&
		state.clear_halts==number+1,"USB ClearHalt clears the endpoint stall");
	check(!usb_object_endpoint_call(session,"ResetEndpoint",0x82)&&
		state.clear_halts==number+1,
		"USB ResetEndpoint stays distinct from ClearHalt");
	check(!usb_object_alt_call(session,1)&&
		!loop_object_get(session,"State",&root)&&
		ipcbus_view_int(ipcbus_view_get(root,"alternate"),&number)&&number==1,
		"USB SetAlternate updates the claimed interface setting");
	check(usb_object_transfer(session,0x82,8,1000)==ENOENT&&
		!usb_object_transfer(session,0x83,8,1000),
		"USB Transfer follows the current alternate endpoint set");
	check(!usb_object_empty_call(session,"Close"),
		"Close releases the interface session claim");
	r=usb_object_session_bus(path,42,session,sizeof(session));
	if(!check(!r,"ClaimInterface records the opening bus"))goto out;
	check(!usb_object_alt_call(session,1),
		"select the alternate for the bus-owned session");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"endpoint");ipcbus_write_int(&w,0x83);
	ipcbus_write_key(&w,"length");ipcbus_write_int(&w,8);
	ipcbus_write_key(&w,"timeout_ms");ipcbus_write_int(&w,1000);
	ipcbus_write_map_end(&w);
	check(!loop_object_finish(&w,&data,&len)&&
		loop_object_call_bus(session,"Transfer",data,len,0,43,
		&reply_length)==EACCES,
		"a different bus cannot transfer on a claimed USB session");
	check(!loop_object_call_bus(session,"Transfer",data,len,0,42,
		&reply_length)&&
		ipcbus_view_int(ipcbus_view_get(ipcbus_view_root(reply,reply_len,NULL),
		"actual_length"),&number)&&number==3,
		"the claiming bus keeps its USB session authority");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);ipcbus_write_map_end(&w);
	check(!loop_object_finish(&w,&data,&len)&&
		loop_object_call_bus(session,"Close",data,len,0,43,&len)==EACCES,
		"a different bus cannot close another bus's USB session");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);ipcbus_write_map_end(&w);
	check(!loop_object_finish(&w,&data,&len)&&
		!loop_object_call_bus(session,"Close",data,len,0,42,&len),
		"the claiming bus closes its own USB session");
	session[0]=0;
	check(usb_object_disconnect_claim(path,0,"only",NULL,NULL,0)==EINVAL,
		"DisconnectClaim requires a filter for only/except modes");
	r=usb_object_disconnect_claim(path,0,"only","ipcbus-usb-test",
		second,sizeof(second));
	if(r)log_error("usb disconnect claim: %d",r);
	check(!r,"DisconnectClaim performs the filtered detach and claim");
	check(usb_object_disconnects==2,
		"DisconnectClaim detaches the matching driver");
	if(second[0])check(!usb_object_empty_call(second,"Close"),
		"close the DisconnectClaim session");
	check(!usb_object_interface_call(path,"ConnectDriver",0)&&
		usb_object_binds==3,"ConnectDriver restores the filtered driver");
	if(!check(!usb_object_session(path,session,sizeof(session)),
	   "open a session for the disconnect test"))goto out;
	r=usb_unregister_device(udev);
	udev=NULL;
	check(!r,"unplug the synthetic USB device with an open session");
	check(ipcbus_kproperty_get(path,"Info",system_value,sizeof(system_value),
		&data_length,NULL)==ENOENT,
		"a removed USB device leaf leaves the collection");
	check(usb_object_transfer(session,0x82,8,1000)==ENODEV,
		"an open USB session reports ENODEV after disconnect");
	check(!usb_object_empty_call(session,"Close"),
		"close a session whose device has disconnected");
out:
	if(session[0])usb_object_empty_call(session,"Close");
	if(second[0])usb_object_empty_call(second,"Close");
	if(udev&&udev->registered)usb_unregister_device(udev);
	if(usb_object_driver.registered)usb_unregister_driver(&usb_object_driver);
	if(state.hcd.bus.registered)usb_unregister_hcd(&state.hcd);
}

static int ipcbus_usb_objects_selftest(void){
	passed=failed=0;
	ipcbus_usb_object_tests();
	log_info("IPCBUS USB object self test done: %u passed, %u failed",
		passed,failed);
	return failed?-1:0;
}

REGISTER_DRIVER_SELFTEST(ipcbus_usb_objects,"ipcbus-usb",
	"IPCBUS USB host device, descriptor and transfer objects",
	ipcbus_usb_objects_selftest,SELFTEST_DEFAULT);
