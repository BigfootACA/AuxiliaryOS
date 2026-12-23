/* SPDX-License-Identifier: GPL-2.0-only */
/* Who may switch what the next OS gets of the Android userdata, and when the key page is wiped. */
#define TAG "fbe-options-test"
#include"../../drivers/soc/firmware/qcom-qtee/fbe.h"
#include<aux/permissions.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<string.h>
#include<sys/ipcbus.h>
#include<kernel/core/log.h>
#include<ipcbus-value.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/vma.h>
#include<kernel/ns/capable.h>
#include<kernel/ns/namespace.h>
#include<kernel/ns/nsproxy.h>
#include<kernel/ns/user.h>
#include<kernel/storage/block.h>
#include<kernel/storage/ufs-key-handoff.h>
#include<kernel/task/fd.h>
#include<kernel/task/task-api.h>
#include<kernel/task/syscall.h>
#include<kernel/tests/selftest.h>

#if defined(CONFIG_FULL_SELFTEST)&&CONFIG_FULL_SELFTEST&&defined(CONFIG_UFS)&&CONFIG_UFS
#define BASE 0x54000000UL

typedef struct test_caller{
	pid_t pid;
	uid_t uid,euid;
	gid_t gid,egid,group;
	uint32_t ngroups;
	uint64_t caps;
	uint8_t role;
	char unit[64];
}test_caller;

static blk_disk_identity identity;
static gendisk parent,userdata_disk;
static uint8_t wrapped[100];
static int fill_result;
static bool fill_stale;

static int fill(void){
	int r=qcom_ufs_key_handoff_disk(&userdata_disk);
	if(!r)r=qcom_ufs_key_handoff_add(UFS_KEY_ROLE_METADATA,wrapped,sizeof(wrapped),NULL);
	if(fill_stale)qcom_fbe_keys_gone();
	return r?:fill_result;
}

static void caller_get(const task*t,test_caller*c){
	*c=(test_caller){.pid=t->pid,.uid=t->uid,.euid=t->euid,.gid=t->gid,.egid=t->egid,.group=t->groups[0],
		.ngroups=t->ngroups,.caps=t->cap_effective,.role=t->aux_role};
	memcpy(c->unit,t->aux_role_unit,sizeof(c->unit));
}

static void caller_set(task*t,const test_caller*c){
	t->pid=c->pid;
	t->uid=c->uid;t->euid=c->euid;
	t->gid=c->gid;t->egid=c->egid;
	t->groups[0]=c->group;t->ngroups=c->ngroups;
	t->cap_effective=c->caps;
	t->aux_role=c->role;
	memcpy(t->aux_role_unit,c->unit,sizeof(t->aux_role_unit));
}

/* A connection is bound to who opened it, so each caller opens its own. */
static void caller_open(task*t,const test_caller*c,int*bus){
	if(*bus>=0)fd_close(*bus);
	caller_set(t,c);
	*bus=(int)syscall_dispatch(SYS_ipcbus_create,0,0,0,0,0,0);
}

static int bus_call(mm_struct*mm,int bus,const char*method,const char*option){
	static const char path[]=FBE_IPCBUS_PATH;
	const void*payload=NULL;
	size_t length=0;
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	if(option){
		ipcbus_write_key(&w,!strcmp(method,"Unlock")?"pin":"option");
		ipcbus_write_string(&w,option);
	}
	ipcbus_write_map_end(&w);
	int r=ipcbus_writer_finish(&w,&payload,&length);
	if(!r&&(mm_copy_to_user(mm,BASE,path,sizeof(path))||mm_copy_to_user(mm,BASE+128,method,strlen(method)+1U)||
		mm_copy_to_user(mm,BASE+512,payload,length)))r=EFAULT;
	ipcbus_writer_fini(&w);
	if(r)return -r;
	struct ipcbus_call_args args={
		.path=BASE,.name=BASE+128,.data=BASE+512,.len=(uint32_t)length,.reply=BASE+1024,.reply_cap=256,
	};
	if(mm_copy_to_user(mm,BASE+256,&args,sizeof(args)))return -EFAULT;
	intn_t rc=syscall_dispatch(SYS_ipcbus_call,(uintn_t)bus,BASE+256,0,0,0,0);
	if(rc<0)return (int)rc;
	return mm_copy_from_user(mm,&args,BASE+256,sizeof(args))?-EFAULT:(int)args.status;
}

static int64_t option_error;	/* the error that came with the last option_is() */

/* What Options says of one option. */
static bool option_is(mm_struct*mm,int bus,const char*option,bool enabled,const char*source){
	static const char path[]=FBE_IPCBUS_PATH,name[]="Options";
	static uint8_t raw[512];
	struct ipcbus_prop_args args={.path=BASE,.name=BASE+128,.data=BASE+1024,.len=sizeof(raw)};
	bool on=!enabled;
	size_t length=0;
	if(mm_copy_to_user(mm,BASE,path,sizeof(path))||mm_copy_to_user(mm,BASE+128,name,sizeof(name))||
		mm_copy_to_user(mm,BASE+256,&args,sizeof(args)))return false;
	if(syscall_dispatch(SYS_ipcbus_property_get,(uintn_t)bus,BASE+256,0,0,0,0)<0)return false;
	if(mm_copy_from_user(mm,&args,BASE+256,sizeof(args))||args.len>sizeof(raw)||
		mm_copy_from_user(mm,raw,BASE+1024,args.len))return false;
	ipcbus_view one=ipcbus_view_get(ipcbus_view_root(raw,args.len,NULL),option);
	if(!one.at||!ipcbus_view_bool(ipcbus_view_get(one,"enabled"),&on)||on!=enabled)return false;
	if(!ipcbus_view_int(ipcbus_view_get(one,"error"),&option_error))return false;
	const char*from=ipcbus_view_string(ipcbus_view_get(one,"source"),&length);
	return from&&length==strlen(source)&&!memcmp(from,source,length);
}

/* How many Changed events waited; they are taken. */
static unsigned changes(ipcbus_kconn*watcher){
	struct ipcbus_recv_ent event;
	unsigned n=0;
	size_t got=0;
	while(!ipcbus_kconn_recv(watcher,NULL,0,&event,1,0,&got)&&got){
		if(event.type==IPCBUS_MSG_EVENT)n++;
		if(event.off!=IPCBUS_OFF_NONE)(void)ipcbus_kconn_recv(watcher,&event.handle,1,NULL,0,0,&got);
	}
	return n;
}

static bool page_clear(const uint8_t*page){
	for(size_t i=0;i<UFS_KEY_HANDOFF_SIZE;i++)if(page[i])return false;
	return true;
}

static bool page_filled(const uint8_t*page){
	const ufs_key_handoff*h=(const void*)page;
	return h->magic==UFS_KEY_HANDOFF_MAGIC&&h->count==1U&&h->entries[0].role==UFS_KEY_ROLE_METADATA&&
		!memcmp(h->entries[0].wrapped,wrapped,sizeof(wrapped));
}

static int fbe_options_selftest(void){
	unsigned passed=0,failed=0;
	#define check(c,w) do{if(c)passed++;else{failed++;log_error("FAIL fbe-options: %s",w);}}while(0)
	static const char*const names[QCOM_FBE_OPTIONS]={"vhdx-scan","key-handoff","next-os-write"};
	task*self=task_current();
	mm_struct*old_mm=self?self->mm:NULL,*mm=mm_new();
	fd_table*old_files=self?self->files:NULL,*table=fdtable_new();
	nsproxy*initial=NULL,*other=NULL;
	test_caller saved,admin,service;
	bool borrowed=false;
	uint64_t physical=0;
	const uint8_t*page=NULL;
	ipcbus_kconn*watcher=NULL;
	ipcbus_ksub*watch=NULL;
	int bus=-1;

	if(!self||!mm||!table){
		check(false,"allocate the caller fixture");
		goto out;
	}
	caller_get(self,&saved);
	admin=saved;
	admin.pid=saved.pid?:42;
	admin.uid=admin.euid=0;
	admin.gid=admin.egid=0;
	admin.ngroups=0;
	admin.caps=NS_CAP_FULL;
	admin.role=AUX_ROLE_ADMIN;
	admin.unit[0]=0;
	service=admin;
	service.role=AUX_ROLE_SERVICE;
	strlcpy(service.unit,"android-data",sizeof(service.unit));
	memset(wrapped,0x5a,sizeof(wrapped));
	identity.scsi_valid=true;
	parent.identity=&identity;
	userdata_disk.parent=&parent;
	userdata_disk.partition.scheme=BLK_PARTITION_GPT;
	userdata_disk.start_sector=2048;
	userdata_disk.capacity=8192;
	fill_result=0;
	fill_stale=false;

	int r=mm_map_area(mm,BASE,2*PAGE_SIZE,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,NULL,0);
	check(!r,"map the borrowed user memory");
	if(r)goto out;
	self->mm=mm;
	self->files=table;
	borrowed=true;
	bus=(int)syscall_dispatch(SYS_ipcbus_create,0,0,0,0,0,0);
	check(bus>=0,"open an ipcbus connection");
	if(bus<0)goto out;
	qcom_fbe_test_options(0);
	qcom_fbe_test_fill=fill;
	r=qcom_fbe_options_register();
	check(!r,"register the options interface");
	if(r)goto out;
	r=ipcbus_kconn_create(0,&watcher);
	if(!r)r=ipcbus_kconn_subscribe(watcher,FBE_IPCBUS_PATH,"Changed",0,&watch);
	check(!r,"follow the Changed events");
	if(r)goto out;

	for(unsigned i=0;i<QCOM_FBE_OPTIONS;i++)check(option_is(mm,bus,names[i],false,"off"),"every option starts off");
	check(!qcom_ufs_key_handoff_enabled()&&!qcom_ufs_key_handoff_write_enabled(),"the key page starts off");

	/* Refusals: each differs from an accepted caller in one thing. */
	test_caller who=admin;
	who.role=AUX_ROLE_NONE;
	caller_open(self,&who,&bus);
	check(bus_call(mm,bus,"Enable","key-handoff")==-EACCES,"root without the admin role, as adb root, is refused");
	who=admin;
	who.caps&=~(UINT64_C(1)<<NS_CAP_SYS_ADMIN);
	caller_open(self,&who,&bus);
	check(bus_call(mm,bus,"Enable","key-handoff")==-EACCES,"an administrator short of a capability is refused");
	who=admin;
	who.uid=who.euid=2000;
	who.caps=0;
	who.role=AUX_ROLE_NONE;
	caller_open(self,&who,&bus);
	check(bus_call(mm,bus,"Enable","key-handoff")==-EACCES,"adb shell is refused");
	who.uid=who.euid=10001;
	who.ngroups=1;
	who.group=AUX_MOUNT_GID;
	caller_open(self,&who,&bus);
	check(bus_call(mm,bus,"Enable","vhdx-scan")==-EACCES&&bus_call(mm,bus,"Disable","vhdx-scan")==-EACCES&&
		bus_call(mm,bus,"Scan",NULL)==-EACCES,"an app is refused, in the mount group as well");
	who=service;
	strlcpy(who.unit,"mount-manager",sizeof(who.unit));
	caller_open(self,&who,&bus);
	check(bus_call(mm,bus,"Enable","key-handoff")==-EACCES,"another service is refused");
	who=service;
	who.uid=who.euid=10001;
	who.caps=0;
	caller_open(self,&who,&bus);
	check(bus_call(mm,bus,"Enable","key-handoff")==-EACCES,"the settings service as another user is refused");
	initial=task_nsproxy_get(self);
	bool userns_enabled=userns_test_set_enabled(true);
	check(initial&&!nsproxy_clone(initial,CLONE_NEWUSER,&other),"create another user namespace");
	(void)userns_test_set_enabled(userns_enabled);
	if(other){
		caller_open(self,&admin,&bus);
		(void)task_nsproxy_install(self,other);
		other=NULL;
		int admin_status=bus_call(mm,bus,"Enable","key-handoff");
		caller_open(self,&service,&bus);
		int service_status=bus_call(mm,bus,"Enable","key-handoff");
		(void)task_nsproxy_install(self,initial);
		initial=NULL;
		check(admin_status==-EACCES&&service_status==-EACCES,"root of another user namespace is refused");
	}
	check(option_is(mm,bus,"key-handoff",false,"off")&&option_is(mm,bus,"vhdx-scan",false,"off"),
		"no refused call changes an option");

	/* Dependency and sources. */
	caller_open(self,&admin,&bus);
	check(bus_call(mm,bus,"Enable","userdata")==-EINVAL&&bus_call(mm,bus,"Enable",NULL)==-EINVAL,
		"an unknown or missing option is invalid");
	check(bus_call(mm,bus,"Enable","next-os-write")==-EPERM,"next-os-write needs key-handoff");
	check(!bus_call(mm,bus,"Enable","key-handoff")&&option_is(mm,bus,"key-handoff",true,"runtime")&&
		option_is(mm,bus,"next-os-write",false,"off"),"key-handoff alone leaves the write off");
	uint64_t described=0;
	check(!qcom_ufs_key_handoff_page(&physical),"the key page exists once it is on");
	check(!qcom_ufs_key_handoff_describe(&described)&&described==physical&&qcom_ufs_key_handoff_describe(NULL)==EINVAL,
		"ACPI describes that page");
	if(physical)page=(const uint8_t*)mm_phys_to_virt(physical);
	check(page&&page_clear(page),"the key page is empty until a handoff");
	check(!bus_call(mm,bus,"Enable","next-os-write")&&qcom_ufs_key_handoff_write_enabled(),
		"next-os-write goes on after key-handoff");
	check(!bus_call(mm,bus,"Disable","key-handoff")&&option_is(mm,bus,"next-os-write",false,"off")&&
		!qcom_ufs_key_handoff_write_enabled(),"key-handoff off takes the write with it");
	check(!bus_call(mm,bus,"Enable","key-handoff")&&option_is(mm,bus,"next-os-write",false,"off"),
		"the write does not come back by itself");
	caller_open(self,&service,&bus);
	check(!bus_call(mm,bus,"Disable","key-handoff")&&option_is(mm,bus,"key-handoff",true,"runtime"),
		"the setting does not undo what an administrator switched on");
	caller_open(self,&admin,&bus);
	check(!bus_call(mm,bus,"Disable","key-handoff"),"the administrator switches it off");
	caller_open(self,&service,&bus);
	check(!bus_call(mm,bus,"Enable","key-handoff")&&option_is(mm,bus,"key-handoff",false,"runtime"),
		"the setting does not override that either");
	check(!bus_call(mm,bus,"Disable","key-handoff")&&!bus_call(mm,bus,"Enable","key-handoff")&&
		option_is(mm,bus,"key-handoff",true,"config"),"a setting changed later applies");

	/* The page follows the handoff. */
	if(page){
		check(!qcom_fbe_test_handoff(true)&&page_filled(page),"a handoff fills the page");
		check(bus_call(mm,bus,"Disable","key-handoff")==-EBUSY&&bus_call(mm,bus,"Enable","vhdx-scan")==-EBUSY,
			"nothing changes once a handoff started");
		check(qcom_fbe_unlock("1234")==EBUSY,"CE is not unlocked under a handoff");
		(void)qcom_fbe_test_handoff(false);
		check(page_clear(page),"a cancelled handoff wipes the page");
		check(!qcom_fbe_test_handoff(true)&&page_filled(page),"the next handoff fills it again");
		qcom_fbe_keys_gone();
		check(page_clear(page)&&qcom_fbe_frozen(),"an unmount wipes the page at once, with the handoff still under way");
		(void)qcom_fbe_test_handoff(false);
		(void)changes(watcher);
		fill_result=EBUSY;
		check(qcom_fbe_test_handoff(true)==EBUSY&&page_clear(page)&&!qcom_fbe_frozen(),
			"a handoff during an unlock is asked to retry");
		check(!changes(watcher)&&option_is(mm,bus,"key-handoff",true,"config")&&!option_error,"and that is no failure");
		fill_result=EIO;
		check(!qcom_fbe_test_handoff(true)&&page_clear(page),"a failed fill goes on without any key");
		check(changes(watcher)==1&&option_is(mm,bus,"key-handoff",true,"config")&&option_error==EIO,
			"Options says why, and Changed says so once");
		check(option_is(mm,bus,"next-os-write",false,"off")&&!option_error,"an option that is off did not fail");
		(void)qcom_fbe_test_handoff(false);
		check(option_is(mm,bus,"key-handoff",true,"config")&&option_error==EIO,"the reason outlives that handoff");
		(void)changes(watcher);
		check(!qcom_fbe_test_handoff(true)&&!changes(watcher),"the same failure is not told again");
		(void)qcom_fbe_test_handoff(false);
		fill_result=0;
		check(!qcom_fbe_test_handoff(true)&&option_is(mm,bus,"key-handoff",true,"config")&&!option_error,
			"a handoff that works clears the reason");
		(void)qcom_fbe_test_handoff(false);
		fill_stale=true;
		check(qcom_fbe_test_handoff(true)==ESTALE,"userdata unmounted meanwhile stops the handoff");
		(void)qcom_fbe_test_handoff(false);
		check(page_clear(page),"and leaves no key");
		fill_stale=false;
		check(!fill()&&page_filled(page),"put keys in the page");
		check(!bus_call(mm,bus,"Disable","key-handoff")&&page_clear(page)&&option_is(mm,bus,"key-handoff",false,"off"),
			"the setting going back to off wipes the page");
		check(!qcom_fbe_test_handoff(true)&&page_clear(page),"a handoff with the option off carries no key");
		(void)qcom_fbe_test_handoff(false);
	}

	/* No part in the handoffs at all. */
	(void)changes(watcher);
	qcom_fbe_test_join=ENOMEM;
	check(qcom_fbe_handoff_register()==ENOMEM&&qcom_fbe_handoff_register()==ENOMEM&&changes(watcher)==1&&
		option_is(mm,bus,"key-handoff",false,"off")&&option_error==ENOMEM,
		"Options shows that no handoff can carry the keys");
	check(option_is(mm,bus,"vhdx-scan",false,"off")&&!option_error,"which is nothing to the scan");
	qcom_fbe_test_join=0;

	/* The boot parameter 0 wins over everyone. */
	qcom_fbe_test_options(1U<<QCOM_FBE_KEY_HANDOFF);
	check(bus_call(mm,bus,"Enable","key-handoff")==-EPERM,"the setting cannot override the boot parameter 0");
	caller_open(self,&admin,&bus);
	check(bus_call(mm,bus,"Enable","key-handoff")==-EPERM&&bus_call(mm,bus,"Enable","next-os-write")==-EPERM&&
		option_is(mm,bus,"key-handoff",false,"boot"),"nor can an administrator");
	check(!bus_call(mm,bus,"Enable","vhdx-scan")&&option_is(mm,bus,"vhdx-scan",true,"runtime"),
		"the other options are not affected");
	check(bus_call(mm,bus,"Scan",NULL)==-ENODEV,"there is nothing to scan before the mount");

out:
	if(self&&mm&&table)caller_set(self,&saved);
	qcom_fbe_test_fill=NULL;
	if(watch)ipcbus_ksub_destroy(watch);
	if(watcher)ipcbus_kconn_destroy(watcher);
	qcom_fbe_options_unregister();
	qcom_fbe_test_options(0);
	if(initial)nsproxy_put(initial);
	if(other)nsproxy_put(other);
	if(borrowed){
		if(bus>=0)fd_close(bus);
		self->mm=old_mm;
		self->files=old_files;
	}
	if(table)fdtable_unref(table);
	if(mm)mm_unref(mm);
	#undef check
	log_info("FBE options self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(fbe_options,"fbe-options","Android userdata options and key page",
	fbe_options_selftest,SELFTEST_DEFAULT);
#endif
