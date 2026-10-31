/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "ipcbus-objects-test"
#include<defines.h>
#include<errno.h>
#include<sys/types.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/core/system-state.h>
#include<kernel/core/sysrq.h>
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
#include<kernel/storage/mtd.h>
#include<kernel/mm/shmem.h>
#include<kernel/mm/vma.h>
#include<kernel/net/ipv4.h>
#include<kernel/net/ipv6.h>
#include<kernel/net/netdevice.h>
#include<kernel/net/socket.h>
#include<kernel/net/tcp.h>
#include<kernel/net/udp.h>
#include<kernel/usb/usb.h>
#include<net/if_arp.h>
#include<net/route.h>
#include<netinet/in.h>
#include<sys/socket.h>
#include<linux/if_ether.h>
#include"../../drivers/storage/block/block-inventory-private.h"
#include"../../firmware/acpi/object-private.h"
#if defined(__aarch64__)
#include"../../kexec/linux/linux-private.h"
#endif
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include<kernel/tests/selftest.h>
#include"../../ipc/ipcbus/ipcbus-private.h"
#include"../../drivers/base/bus-private.h"
#include"../../kernel/log/log-private.h"
#include"../../fs/procfs/procfs/procfs-private.h"
#include"usb-selftest/usb-selftest-private.h"
#undef passed
#undef failed
#undef check

static unsigned passed,failed;
static uint64_t reply[131072];
static size_t reply_len;

static bool check(bool good,const char*message){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",message);}
	return good;
}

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
	int r=ipcbus_kconn_call(NULL,path,name,request,request_len,reply,sizeof(reply),&reply_len,&status,1000);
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
	if(!r)r=call("/kernel/ipcbus","List",data,len);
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

static int properties_uid(const char*path,const ipcbus_kread*read,int64_t*uid){
	ipcbus_writer w;
	const void*data;
	size_t len;
	ipcbus_method*m=NULL;
	perm_cred cred={.uid=read->uid,.gid=read->gid,.ngroups=read->ngroups};
	ipcbus_kcall kc;
	int32_t status=0;
	memcpy(cred.groups,read->groups,read->ngroups*sizeof(read->groups[0]));
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"path");ipcbus_write_string(&w,path);
	ipcbus_write_map_end(&w);
	int r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_call_lookup("/kernel/ipcbus","Properties",&cred,&m);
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
		{.name="RootAct",.call=trust_act},
	};
	static const kobject_bus_desc desc={
		.properties=props,.nproperties=ARRAY_SIZE(props),
		.methods=methods,.nmethods=ARRAY_SIZE(methods),.changed_mode=0400,
	};
	kobject_bus*bus=NULL;
	ipcbus_kconn*c1=NULL,*c2=NULL,*c3=NULL,*c4=NULL;
	ipcbus_ksub*sub1=NULL,*sub2=NULL,*prefix1=NULL,*prefix2=NULL;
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
		self->mm=probe_mm;
		self->euid=1234;
		check(!ipcbus_policy_allows("/kernel/device/late")&&
			!ipcbus_policy_allows("/kernel/driver/late")&&ipcbus_policy_allows("/kernelx/late"),
			"userspace cannot squat on reserved names before lazy publication");
		self->euid=0;
		check(ipcbus_policy_allows("/kernel/device/root"),
			"host root may publish where the kernel names objects");
		self->mm=saved_mm;
		self->euid=saved_euid;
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
		check(!list_mode("/kernel/test/ipcbus-trust","RootAct",IPCBUS_OBJ_METHOD,&mode)&&
			mode==0600,"an unspecified method starts root-only");
		check(!ipcbus_entry_get(IPCBUS_KIND_PROPERTY,"/kernel/test/ipcbus-trust","Owner",false,&entry)&&
			entry&&entry->prop,"find the published property entry");
		if(entry&&entry->prop){
			perm_cred cred={.uid=0};
			perm_cred user={.uid=1234};
			check(ipcbus_perm_change(entry,&entry->prop->perm,&cred,IPCBUS_PERM_MODE,0,0,0666,NULL,0)==EPERM,
				"userspace cannot change permissions on a kernel-owned object");
			check(!ipcbus_policy_may_hold(entry,&user)&&ipcbus_policy_may_hold(entry,&cred),
				"no user policy grants replacement of a kernel-owned name, root keeps it");
			check(!ipcbus_kconn_create(0,&c1)&&!ipcbus_kconn_create(0,&c2)&&
				!ipcbus_kconn_watch(c1,"/kernel/test/ipcbus-trust","Owner",1,&sub1)&&
				!ipcbus_kconn_watch(c2,"/kernel/test/ipcbus-trust","Owner",2,&sub2),
				"watch one caller-sensitive property from two callers");
			check(!ipcbus_kconn_create(0,&c3)&&!ipcbus_kconn_create(0,&c4)&&
				!ipcbus_kconn_subscribe_ex(c3,"/kernel/test/ipcbus-trust",NULL,
					IPCBUS_REG_PREFIX|IPCBUS_REG_PROPERTY,3,&prefix1)&&
				!ipcbus_kconn_subscribe_ex(c4,"/kernel/test/ipcbus-trust",NULL,
					IPCBUS_REG_PREFIX|IPCBUS_REG_PROPERTY,4,&prefix2),
				"watch the same property through a prefix from two callers");
			if(c1&&c2&&sub1&&sub2&&c3&&c4&&prefix1&&prefix2){
				drain(c1);drain(c2);drain(c3);drain(c4);
				((ipcbus_sub*)sub1)->read_ctx.uid=1111;((ipcbus_sub*)sub1)->cred.uid=1111;
				((ipcbus_sub*)sub2)->read_ctx.uid=2222;((ipcbus_sub*)sub2)->cred.uid=2222;
				((ipcbus_sub*)prefix1)->read_ctx.uid=3333;((ipcbus_sub*)prefix1)->cred.uid=3333;
				((ipcbus_sub*)prefix2)->read_ctx.uid=4444;((ipcbus_sub*)prefix2)->cred.uid=4444;
				check(!kobject_bus_update(bus,0),"publish a caller-sensitive change");
				int64_t a=0,b=0,c=0,d=0;
				check(!recv_changed(c1,&a,1000)&&a==1111,"first watcher gets its own value");
				check(!recv_changed(c2,&b,1000)&&b==2222,"second watcher does not reuse the first payload");
				check(!recv_changed(c3,&c,1000)&&c==3333,"first prefix watcher gets its own value");
				check(!recv_changed(c4,&d,1000)&&d==4444,"second prefix watcher gets its own value");
				int check_r=ipcbus_perm_change(entry,&entry->prop->perm,NULL,IPCBUS_PERM_MODE,0,0,0400,NULL,0);
				check(!check_r&&!kobject_bus_update(bus,0),"revoke property read access before a change");
				check(recv_changed(c1,&a,0)==EAGAIN&&recv_changed(c2,&b,0)==EAGAIN,
					"revoked watchers receive no refreshed value");
				check(recv_changed(c3,&c,0)==EAGAIN&&recv_changed(c4,&d,0)==EAGAIN,
					"revoked prefix watchers receive no refreshed value");
				(void)ipcbus_perm_change(entry,&entry->prop->perm,NULL,IPCBUS_PERM_MODE,0,0,0444,NULL,0);
			}
			if(prefix1)ipcbus_ksub_destroy(prefix1);
			if(prefix2)ipcbus_ksub_destroy(prefix2);
			if(sub1)ipcbus_ksub_destroy(sub1);
			if(sub2)ipcbus_ksub_destroy(sub2);
			if(c1)ipcbus_kconn_destroy(c1);
			if(c2)ipcbus_kconn_destroy(c2);
			if(c3)ipcbus_kconn_destroy(c3);
			if(c4)ipcbus_kconn_destroy(c4);
			ipcbus_entry_put(entry);entry=NULL;
		}
		ipcbus_kread caller={.uid=4321,.gid=5432,.pid=42,.tgid=42,.ngroups=1,.groups={6543}};
		got=0;
		check(!properties_uid("/kernel/test/ipcbus-trust",&caller,&got)&&got==4321,
			"global Properties evaluates caller-sensitive values for its caller");
		kobject_bus_unregister(bus);
	}
}

static int ipcbus_trust_selftest(void){
	passed=failed=0;
	trust_tests();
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

static int identity_method_ctx_as(uid_t uid,const char*path,const char*name,const void*request,
	size_t request_len,file*const*files,size_t nfiles,const ipcbus_kread*read,size_t*reply_len){
	perm_cred cred={.uid=uid,.gid=0};
	ipcbus_method*method=NULL;
	ipcbus_kcall call;
	int32_t status=0;
	int r=ipcbus_call_lookup(path,name,&cred,&method);
	if(r)return r;
	call=(ipcbus_kcall){.req=request,.req_len=request_len,.files=files,.nfiles=nfiles,
		.kreply=reply,.cap=sizeof(reply),.cred=&cred,.read=read};
	r=kmethod_invoke(method,&call,&status);
	ipcbus_method_put(method);
	if(r)return r;
	*reply_len=call.reply_len;
	return status<0?-status:0;
}

static int identity_method_files_as(uid_t uid,const char*path,const char*name,const void*request,
	size_t request_len,file*const*files,size_t nfiles,size_t*reply_len){
	return identity_method_ctx_as(uid,path,name,request,request_len,files,nfiles,NULL,reply_len);
}

static int identity_method_as(uid_t uid,const char*path,const char*name,const void*request,
	size_t request_len,size_t*reply_len){
	return identity_method_files_as(uid,path,name,request,request_len,NULL,0,reply_len);
}

static int identity_method(const char*path,const char*name,const void*request,size_t request_len,
	size_t*reply_len){
	return identity_method_as(0,path,name,request,request_len,reply_len);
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
		off=fdt_subnode_offset(tree,0,"ipcbus-mainline");
		if(off<0)return NULL;
		nodes[0]=(of_node){.fdt=&tree,.node=off};
		off=fdt_subnode_offset(tree,0,"ipcbus-downstream");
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
	log_info("identity fixtures: parent=%s child=%s firmware=%s downstream=%s",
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
	check(device_page(7,&device_stale,page_path,&(identity_page){0})==EAGAIN,
		"a device cursor is rejected after device relations change");
	page_path[0]=0;
	check(driver_page(7,&stale,page_path,&(identity_page){0})==EAGAIN,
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
	check(reader_started&&!wait_for_completion_timeout(&reader_entered,1000),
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
	check(reader_started&&!wait_for_completion_timeout(&remove_entered,1000),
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
	if(!r)r=identity_method("/kernel/uevent","Replay",data,len,&rlen);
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
	if(!r)r=identity_method("/kernel/uevent","Replay",data,len,&rlen);
	ipcbus_writer_fini(&w);
	check(r==EINVAL,"Replay rejects unknown request keys");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"after");ipcbus_write_int(&w,after+1000);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=identity_method("/kernel/uevent","Replay",data,len,&rlen);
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
	if(!r)r=identity_method("/kernel/uevent","Replay",data,len,&rlen);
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
	check(!ipcbus_kproperty_get(path,"Info",value,sizeof(value),&len,NULL)&&
		view_is_string(ipcbus_view_get(ipcbus_view_root(value,len,NULL),"name"),"ipcbus-block"),
		"block leaf Info is a typed inventory record");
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
	check(!del_disk(disk),"remove the synthetic block inventory fixture");
	disk=NULL;
	block_objects_flush();
	check(ipcbus_kproperty_get(path,"Info",value,sizeof(value),&len,NULL)==ENOENT,
		"block removal retires the inventory leaf");
}

static void system_proc_formatter_tests(void){
	text_buffer text={0};
	check(!build_meminfo(&text)&&text.data&&
		strstr(text.data,"MemTotal:")&&strstr(text.data,"MemAvailable:")&&
		strstr(text.data,"SwapTotal:")&&
		strstr(text.data,"KernelHeap:"),
		"proc meminfo is formatted from the system memory snapshot");
	free(text.data);text=(text_buffer){0};
	check(!build_filesystems(&text)&&text.data&&strstr(text.data,"nodev\tproc\n"),
		"proc filesystems preserves Linux nodev formatting");
	free(text.data);text=(text_buffer){0};
	check(!build_cpuinfo(&text)&&text.data&&strstr(text.data,"processor\t: 0")&&
		strstr(text.data,"model name\t: ")&&strstr(text.data,"Features\t: "),
		"proc cpuinfo is formatted from the CPU topology snapshot");
	free(text.data);text=(text_buffer){0};
	check(!build_interrupts(&text)&&text.data&&strstr(text.data,"CPU0\n"),
		"proc interrupts is formatted from the interrupt snapshot");
	free(text.data);text=(text_buffer){0};
	check(!build_uptime(&text)&&text.data&&strstr(text.data," 0.00\n"),
		"proc uptime keeps the Linux idle column unmeasured");
	free(text.data);text=(text_buffer){0};
	check(!build_version(&text)&&text.data&&strstr(text.data,"AuxiliaryOS version "),
		"proc version uses the same identity snapshot");
	free(text.data);
}

static void system_object_tests(void){
	system_memory memory;
	kernel_identity identity;
	ipcbus_view view={0};
	size_t rlen=0;
	int64_t value=0,total=0,generation=0;
	system_memory_get(&memory);
	system_identity_get(&identity);
	check(!system_property("Memory",&view)&&
		ipcbus_view_int(ipcbus_view_get(view,"total_bytes"),&total)&&
		total==(int64_t)memory.total_bytes&&
		ipcbus_view_int(ipcbus_view_get(view,"free_bytes"),&value)&&
		value==(int64_t)memory.free_bytes&&
		ipcbus_view_is_null(ipcbus_view_get(view,"buffers_bytes"))&&
		ipcbus_view_is_null(ipcbus_view_get(view,"slab_bytes")),
		"system Memory uses the same byte counters as procfs");
	check(!system_property("Uptime",&view)&&
		ipcbus_view_int(ipcbus_view_get(view,"uptime_ns"),&value)&&value>0&&
		ipcbus_view_is_null(ipcbus_view_get(view,"idle_cpu_ns")),
		"system Uptime reports ns and leaves unmeasured idle NULL");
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
		view_has_string(ipcbus_view_get(view,"channels"),"Changed")&&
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

static int mount_method_status(
	const char*name,const void*request,size_t request_len,uint32_t uid
){
	ipcbus_method*m=NULL;
	perm_cred cred={.uid=uid};
	int32_t status=0;
	task*t=task_current();
	ipcbus_kcall kc={.req=request,.req_len=request_len,.kreply=reply,
		.cap=sizeof(reply),.cred=&cred};
	kc.who.uid=uid;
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
		instance==FILESYSTEM_MOUNT_NS_INITIAL&&
		view_is_string(ipcbus_view_get(self_reply,"path"),"/kernel/mounts/1"),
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
	check(view_is_string(ipcbus_view_get(self_reply,"path"),"/kernel/mounts/1")&&
		ipcbus_view_int(ipcbus_view_get(self_reply,"instance"),&instance)&&
		instance==FILESYSTEM_MOUNT_NS_INITIAL,
		"ForTask selects the caller's mount namespace");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"pid");ipcbus_write_int(&w,self->pid);
	ipcbus_write_key(&w,"start_ns");ipcbus_write_int(&w,task_start_ns(self)+1);
	ipcbus_write_map_end(&w);
	check(!ipcbus_writer_finish(&w,&data,&len)&&
		mount_method_status("ForTask",data,len,0)==ESRCH,
		"ForTask rejects a stale task start identity");
	ipcbus_writer_fini(&w);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"pid");ipcbus_write_int(&w,self->pid);
	ipcbus_write_key(&w,"start_ns");ipcbus_write_int(&w,task_start_ns(self));
	ipcbus_write_map_end(&w);
	check(!ipcbus_writer_finish(&w,&data,&len)&&
		mount_method_status("ForTask",data,len,1234)==EACCES,
		"ForTask requires TaskRead of the selected task");
	ipcbus_writer_fini(&w);
	check(!object_property("/kernel/mounts/1","Entries",&view)&&
		ipcbus_view_int(ipcbus_view_get(view,"generation"),&generation)&&
		ipcbus_view_int(ipcbus_view_get(view,"count"),&count)&&count>0,
		"mount Entries is a generation and count summary");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"property");ipcbus_write_string(&w,"Entries");
	ipcbus_write_key(&w,"generation");ipcbus_write_int(&w,generation);
	ipcbus_write_map_end(&w);
	check(!ipcbus_writer_finish(&w,&data,&len)&&
		!call("/kernel/mounts/1","Snapshot",data,len),
		"Snapshot returns the pinned mount list");
	ipcbus_writer_fini(&w);
	ipcbus_view entries=ipcbus_view_root(reply,reply_len,NULL);
	check((int64_t)ipcbus_view_count(entries)==count,
		"Snapshot count matches the Entries summary");
	filesystem_mount_record*records=NULL;
	size_t written=0,total=0;
	check(!filesystem_mount_namespace_snapshot(FILESYSTEM_MOUNT_NS_INITIAL,
		NULL,0,&written,&total)&&total==(size_t)count,
		"mount snapshot and the bus summary describe the same table");
	if(total&&total<=SIZE_MAX/sizeof(*records)){
		records=malloc(total*sizeof(*records));
		if(records&&!filesystem_mount_namespace_snapshot(
			FILESYSTEM_MOUNT_NS_INITIAL,records,total,&written,&total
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
		call("/kernel/mounts/1","Snapshot",data,len)==EAGAIN,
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
	int32_t status=0;
	task*t=task_current();
	ipcbus_kcall kc={.req=request,.req_len=request_len,.kreply=reply,
		.cap=sizeof(reply),.cred=&cred};
	kc.who.uid=uid;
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

static void task_object_tests(void){
	task*self=task_current();
	char path[64],value[128],saved[64];
	int64_t count=0,generation=0,instance=0,start=0,nice=0,priority=0;
	ipcbus_view view={0};
	check(self!=NULL,"task objects need a current task");
	if(!self)return;
	snprintf(path,sizeof(path),"/kernel/task/%d",(int)self->pid);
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
		view_is_string(ipcbus_view_get(view,"path"),"/kernel/mounts/1"),
		"task Mounts references the shared namespace object");
	mm_struct*probe=mm_new();
	mm_struct*saved_mm=self->mm;
	uintn_t address=0;
	if(check(probe!=NULL,"prepare a task address space probe")){
		check(!mm_map_area_unmapped(probe,0x10000000,PAGE_SIZE,
			VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0,&address)&&
			address&&
			!mm_write_user(probe,address,"0123456789abcdef",16),
			"map and fill a probe page");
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
		sched_lock_acquire();
		self->mm=saved_mm;
		sched_lock_release();
	}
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
	check(!property_int("/kernel/log","Level",&value)&&value==LOG_INFO,
		"log Level publishes the live threshold");
	ipcbus_writer w;
	const void*data;
	size_t len;
	int32_t status=0;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_int(&w,LOG_DEBUG);
	int r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kproperty_write("/kernel/log","Level",data,len,1000,&status);
	ipcbus_writer_fini(&w);
	check(!r&&status>=0&&!property_int("/kernel/log","Level",&value)&&value==LOG_DEBUG,
		"a reviewed Level write commits through the logging core");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_int(&w,LOG_INFO);
	(void)ipcbus_writer_finish(&w,&data,&len);
	(void)ipcbus_kproperty_write("/kernel/log","Level",data,len,1000,&status);
	ipcbus_writer_fini(&w);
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
		self->euid=4321;
		size_t denied=0;
		check(file_read(one,stream_one,sizeof(stream_one),&denied)==EACCES,
			"a Follow session rechecks its caller after credentials change");
		self->euid=saved;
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
	int r=0;
	for(unsigned i=0;i<16;i++){
		if((r=ipcbus_kconn_recv(conn,NULL,0,&ent,1,timeout_ms,&got))||!got)break;
		if(ent.type==IPCBUS_MSG_CHANGED){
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
		check(!list_mode(path,"ReadTable",IPCBUS_OBJ_METHOD,&mode)&&mode==0500,
			"raw ACPI table reads remain restricted to firmware readers");
		check(!list_mode(path,"Snapshot",IPCBUS_OBJ_METHOD,&mode)&&mode==0555,
			"ACPI table inventory snapshots are readable metadata");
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
		if(observing)check(!recv_changed_name(conn,"Tables",1000),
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
	if(!r)r=identity_method(path,"Show",data,length,&reply_length);
	ipcbus_writer_fini(&w);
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
	if(!r)r=identity_method(path,"Snapshot",data,length,&reply_length);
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
	check(identity_method(path,"Snapshot",NULL,0,&reply_length)==EINVAL,
		"SMBIOS Snapshot requires a request map");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"property");ipcbus_write_string(&w,"Table");
	ipcbus_write_key(&w,"generation");
	ipcbus_write_int(&w,INT64_MAX);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=identity_method(path,"Snapshot",data,length,&reply_length);
	ipcbus_writer_fini(&w);
	check(r==EAGAIN,"SMBIOS Snapshot rejects a stale generation");
	unsigned mode=0;
	check(!list_mode(path,"Load",IPCBUS_OBJ_METHOD,&mode)&&mode==0700&&
		!list_mode(path,"LoadSnapshot",IPCBUS_OBJ_METHOD,&mode)&&mode==0700&&
		!list_mode(path,"Snapshot",IPCBUS_OBJ_METHOD,&mode)&&mode==0500,
		"SMBIOS loading and bulk reads keep restricted modes");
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
		if(observing)check(!recv_changed_name(conn,"Table",1000),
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

static int sysfs_text(const char*path,char*out,size_t capacity){
	size_t length=0;
	int r=sysfs_bytes(path,out,capacity-1,&length);
	if(!r)out[length]=0;
	return r;
}

static void kexec_object_tests(void){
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
#if defined(__aarch64__)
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
	if(observing)check(!recv_changed_name(conn,"Loaded",1000),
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
	if(!r)r=identity_method_ctx_as(1234,"/kernel/ipcbus","Properties",data,length,
		NULL,0,&read,&reply_length);
	ipcbus_writer_fini(&w);
	if(!r){
		ipcbus_view properties=ipcbus_view_root(reply,reply_length,NULL);
		ipcbus_view restricted=ipcbus_view_get(properties,"Image");
		check(ipcbus_view_type(restricted)==IPCBUS_TYPE_MAP&&
			ipcbus_view_is_null(ipcbus_view_get(restricted,"entry")),
			"a non-root caller sees the kexec image identity without its entry");
	}
	kexec_linux_test_clear();
	check(!object_property(path,"Loaded",&loaded)&&ipcbus_view_bool(loaded,&value)&&!value&&
		!sysfs_text("/sys/kernel/kexec_loaded",text,sizeof(text))&&!strcmp(text,"0\n"),
		"clearing a kexec image updates the object and sysfs view");
	if(observing)check(!recv_changed_name(conn,"Loaded",1000),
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
	system_object_tests();
	boot_object_tests();
	mount_object_tests();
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
typedef struct network_object_fixture{
	bool fail_open;
}network_object_fixture;

static int network_object_open(net_device*dev){
	network_object_fixture*fixture=netdev_priv(dev);
	if(fixture&&fixture->fail_open)return EIO;
	return netdev_set_carrier(dev,true);
}

static int network_object_stop(net_device*dev){
	return netdev_set_carrier(dev,false);
}

static int network_object_xmit(net_device*dev,const void*packet,size_t length){
	(void)dev;(void)packet;(void)length;
	return 0;
}

static const net_device_ops network_object_ops={
	.open=network_object_open,
	.stop=network_object_stop,
	.start_xmit=network_object_xmit,
};

static __attribute__((noinline)) int network_object_method(
	uid_t uid,const char*path,const char*name,
	ipcbus_writer*w,size_t*reply_len){
	const void*data;
	size_t len;
	int r=ipcbus_writer_finish(w,&data,&len);
	if(!r)r=identity_method_as(uid,path,name,data,len,reply_len);
	ipcbus_writer_fini(w);
	return r;
}

static __attribute__((noinline)) int network_object_configure(
	const char*path,uid_t uid,
	int64_t instance,bool set_up,bool admin_up,bool set_mtu,uint32_t mtu,
	bool set_address,const void*address,size_t address_len
){
	ipcbus_writer w;
	size_t reply_len;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,instance);
	if(set_up){
		ipcbus_write_key(&w,"admin_up");ipcbus_write_bool(&w,admin_up);
	}
	if(set_mtu){
		ipcbus_write_key(&w,"mtu");ipcbus_write_int(&w,mtu);
	}
	if(set_address){
		ipcbus_write_key(&w,"address");
		ipcbus_write_blob(&w,address,address_len);
	}
	ipcbus_write_map_end(&w);
	return network_object_method(uid,path,"Configure",&w,&reply_len);
}

static __attribute__((noinline)) int network_object_address(
	const char*path,uid_t uid,const char*name,
	int64_t instance,uint8_t family,const void*address,size_t address_len,
	uint32_t prefix,bool lifetime,int64_t valid_until
){
	ipcbus_writer w;
	size_t reply_len;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,instance);
	ipcbus_write_key(&w,"family");ipcbus_write_int(&w,family);
	ipcbus_write_key(&w,"address");
	ipcbus_write_blob(&w,address,address_len);
	ipcbus_write_key(&w,"prefix");ipcbus_write_int(&w,prefix);
	if(lifetime){
		ipcbus_write_key(&w,"valid_until_ns");
		ipcbus_write_int(&w,valid_until);
	}
	ipcbus_write_map_end(&w);
	return network_object_method(uid,path,name,&w,&reply_len);
}

static __attribute__((noinline)) int network_object_snapshot(
	const char*path,uid_t uid,
	int64_t instance,bool with_instance,int64_t generation,
	size_t*reply_len
){
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"property");ipcbus_write_string(&w,"Addresses");
	if(with_instance){
		ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,instance);
	}
	if(generation>=0){
		ipcbus_write_key(&w,"generation");
		ipcbus_write_int(&w,generation);
	}
	ipcbus_write_map_end(&w);
	return network_object_method(uid,path,"Snapshot",&w,reply_len);
}

static __attribute__((noinline)) int network_route_mutate(
	uid_t uid,const char*name,const char*interface,uint8_t family,
	const void*destination,size_t destination_len,uint8_t prefix,
	const void*gateway,size_t gateway_len,uint32_t metric,int64_t table,
	const char*protocol,bool set_flags,uint64_t flags
){
	ipcbus_writer w;
	size_t reply_len;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"entry");ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"family");ipcbus_write_int(&w,family);
	ipcbus_write_key(&w,"destination");
	ipcbus_write_blob(&w,destination,destination_len);
	ipcbus_write_key(&w,"prefix");ipcbus_write_int(&w,prefix);
	ipcbus_write_key(&w,"gateway");
	if(gateway)ipcbus_write_blob(&w,gateway,gateway_len);
	else ipcbus_write_null(&w);
	ipcbus_write_key(&w,"interface");ipcbus_write_string(&w,interface);
	if(metric!=UINT32_MAX){
		ipcbus_write_key(&w,"metric");ipcbus_write_int(&w,metric);
	}
	if(table>=0){
		ipcbus_write_key(&w,"table");ipcbus_write_int(&w,table);
	}
	if(protocol){
		ipcbus_write_key(&w,"protocol");ipcbus_write_string(&w,protocol);
	}
	if(set_flags){
		uint8_t bytes[8];
		for(size_t i=0;i<sizeof(bytes);i++)bytes[i]=flags>>(i*8);
		ipcbus_write_key(&w,"flags");ipcbus_write_blob(&w,bytes,sizeof(bytes));
	}
	ipcbus_write_map_end(&w);
	ipcbus_write_map_end(&w);
	return network_object_method(uid,"/kernel/network/routes",name,&w,&reply_len);
}

static __attribute__((noinline)) int network_route_bad_flags(
	uint8_t family,const void*destination,size_t destination_len,
	uint8_t prefix,const char*interface
){
	ipcbus_writer w;
	size_t reply_len;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"entry");ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"family");ipcbus_write_int(&w,family);
	ipcbus_write_key(&w,"destination");
	ipcbus_write_blob(&w,destination,destination_len);
	ipcbus_write_key(&w,"prefix");ipcbus_write_int(&w,prefix);
	ipcbus_write_key(&w,"interface");ipcbus_write_string(&w,interface);
	ipcbus_write_key(&w,"flags");ipcbus_write_int(&w,RTF_UP);
	ipcbus_write_map_end(&w);
	ipcbus_write_map_end(&w);
	return network_object_method(0,"/kernel/network/routes","Add",&w,&reply_len);
}

static __attribute__((noinline)) int network_route_snapshot(
	uid_t uid,int64_t generation,size_t*reply_len
){
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"property");ipcbus_write_string(&w,"Entries");
	if(generation>=0){
		ipcbus_write_key(&w,"generation");
		ipcbus_write_int(&w,generation);
	}
	ipcbus_write_map_end(&w);
	return network_object_method(uid,"/kernel/network/routes",
		"Snapshot",&w,reply_len);
}

static size_t network_route_interface_count(const char*name){
	ipv4_route_info*route4;
	ipv6_route_info*route6;
	size_t written=0,count=0;
	route4=calloc(IPV4_ROUTE_MAX+IPV4_ADDRESS_MAX,sizeof(*route4));
	route6=calloc(IPV6_ROUTE_MAX+IPV6_ADDRESS_MAX,sizeof(*route6));
	if(!route4||!route6)goto out;
	if(!ipv4_route_snapshot(route4,IPV4_ROUTE_MAX+IPV4_ADDRESS_MAX,
	   &written,NULL))
		for(size_t i=0;i<written;i++)
			if(!strcmp(route4[i].name,name))count++;
	written=0;
	if(!ipv6_route_snapshot(route6,IPV6_ROUTE_MAX+IPV6_ADDRESS_MAX,
	   &written,NULL))
		for(size_t i=0;i<written;i++)
			if(!strcmp(route6[i].name,name))count++;
out:
	free(route4);
	free(route6);
	return count;
}

static __attribute__((noinline)) int network_neighbor_mutate(
	uid_t uid,const char*action,const char*interface,uint8_t family,
	const void*address,size_t address_len,const uint8_t*link,
	const char*state,bool set_flags,uint64_t flags
){
	ipcbus_writer w;
	size_t reply_len;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"entry");ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"family");ipcbus_write_int(&w,family);
	ipcbus_write_key(&w,"address");
	ipcbus_write_blob(&w,address,address_len);
	if(link){
		ipcbus_write_key(&w,"link_address");
		ipcbus_write_blob(&w,link,ETH_ALEN);
	}
	ipcbus_write_key(&w,"interface");ipcbus_write_string(&w,interface);
	if(state){
		ipcbus_write_key(&w,"state");ipcbus_write_string(&w,state);
	}
	if(set_flags){
		uint8_t bytes[8];
		for(size_t i=0;i<sizeof(bytes);i++)bytes[i]=flags>>(i*8);
		ipcbus_write_key(&w,"flags");ipcbus_write_blob(&w,bytes,sizeof(bytes));
	}
	ipcbus_write_map_end(&w);
	ipcbus_write_map_end(&w);
	return network_object_method(uid,"/kernel/network/neighbors",
		action,&w,&reply_len);
}

static __attribute__((noinline)) int network_neighbor_bad_flags(
	uint8_t family,const void*address,size_t address_len,
	const char*interface,const uint8_t*link
){
	ipcbus_writer w;
	size_t reply_len;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"entry");ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"family");ipcbus_write_int(&w,family);
	ipcbus_write_key(&w,"address");
	ipcbus_write_blob(&w,address,address_len);
	ipcbus_write_key(&w,"link_address");ipcbus_write_blob(&w,link,ETH_ALEN);
	ipcbus_write_key(&w,"interface");ipcbus_write_string(&w,interface);
	ipcbus_write_key(&w,"flags");ipcbus_write_int(&w,1);
	ipcbus_write_map_end(&w);
	ipcbus_write_map_end(&w);
	return network_object_method(0,"/kernel/network/neighbors","Add",&w,
		&reply_len);
}

static __attribute__((noinline)) int network_neighbor_flush(
	uid_t uid,const char*interface,int64_t family
){
	ipcbus_writer w;
	size_t reply_len;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	if(interface){
		ipcbus_write_key(&w,"interface");
		ipcbus_write_string(&w,interface);
	}
	if(family>0){
		ipcbus_write_key(&w,"family");ipcbus_write_int(&w,family);
	}
	ipcbus_write_map_end(&w);
	return network_object_method(uid,"/kernel/network/neighbors","Flush",
		&w,&reply_len);
}

static __attribute__((noinline)) int network_neighbor_snapshot(
	uid_t uid,int64_t generation,size_t*reply_len
){
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"property");ipcbus_write_string(&w,"Entries");
	if(generation>=0){
		ipcbus_write_key(&w,"generation");
		ipcbus_write_int(&w,generation);
	}
	ipcbus_write_map_end(&w);
	return network_object_method(uid,"/kernel/network/neighbors",
		"Snapshot",&w,reply_len);
}

static size_t network_neighbor_count(const char*name){
	ipv4_arp_info*arp;
	ipv6_neighbor_info*nd;
	size_t written=0,count=0;
	arp=calloc(IPV4_ARP_MAX,sizeof(*arp));
	nd=calloc(IPV6_NEIGHBOR_MAX,sizeof(*nd));
	if(!arp||!nd)goto out;
	if(!ipv4_arp_snapshot(arp,IPV4_ARP_MAX,&written,NULL))
		for(size_t i=0;i<written;i++)
			if(!strcmp(arp[i].name,name))count++;
	written=0;
	if(!ipv6_neighbor_snapshot(nd,IPV6_NEIGHBOR_MAX,&written,NULL))
		for(size_t i=0;i<written;i++)
			if(!strcmp(nd[i].name,name))count++;
out:
	free(arp);
	free(nd);
	return count;
}

static __attribute__((noinline)) int network_object_list_page(
	size_t limit,const char*after,
	int64_t generation,size_t*reply_len
){
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"limit");ipcbus_write_int(&w,limit);
	if(after){
		ipcbus_write_key(&w,"cursor");ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"after");ipcbus_write_string(&w,after);
		ipcbus_write_key(&w,"generation");
		ipcbus_write_int(&w,generation);
		ipcbus_write_map_end(&w);
	}
	ipcbus_write_map_end(&w);
	return network_object_method(0,"/kernel/network/interfaces",
		"ListPage",&w,reply_len);
}

static bool network_object_flags(const ipcbus_view info,uint64_t*out){
	const uint8_t*bytes;
	size_t length;
	uint64_t value=0;
	bytes=ipcbus_view_blob(ipcbus_view_get(info,"flags"),&length);
	if(!bytes||length!=sizeof(value))return false;
	for(size_t i=0;i<length;i++)value|=((uint64_t)bytes[i])<<(i*8);
	*out=value;
	return true;
}

static void network_interface_object_tests(void){
	static const uint8_t initial_mac[ETH_ALEN]={0x02,0,0,0,0,0x61};
	static const uint8_t changed_mac[ETH_ALEN]={0x02,0,0,0,0,0x62};
	const struct in6_addr address6={
		.s6_addr={0x20,0x01,0x0d,0xb8,0,0,0,0,0,0,0,0,0,0,0,1},
	};
	uint32_t address4=htonl(0xc000020aU);
	static uint8_t value[4096];
	char path[96],renamed[NETDEV_NAME_LEN],first_path[96]={0},second_path[96]={0};
	net_device*dev=NULL;
	network_object_fixture*fixture;
	ipcbus_kconn*conn=NULL;
	ipcbus_ksub*link_sub=NULL,*root_sub=NULL;
	ipcbus_view info,state,summary,statistics,dhcp,reply_view;
	ipcbus_shm_ref shm={0};
	ipv4_address_info info4;
	ipv6_address_info info6;
	size_t len,reply_len=0;
	int64_t instance=0,interface_count_before=0,interface_count_after=0;
	int64_t address_count=0,generation=0,array_count=0;
	uint64_t flags=0;
	int r;

	dev=netdev_alloc(sizeof(*fixture),"ipbnet%d",&network_object_ops);
	check(dev!=NULL,"allocate a network interface object fixture");
	if(!dev)return;
	fixture=netdev_priv(dev);
	dev->type=ARPHRD_ETHER;
	dev->addr_len=ETH_ALEN;
	dev->mtu=1500;
	dev->flags=NETDEV_F_BROADCAST|NETDEV_F_MULTICAST;
	memcpy(dev->dev_addr,initial_mac,sizeof(initial_mac));
	if(!check(netdev_register(dev)==0,
		"register a network interface with the object tree"))goto out;
	snprintf(path,sizeof(path),"/kernel/network/interfaces/link%u",dev->ifindex);
	snprintf(renamed,sizeof(renamed),"ipbren%u",dev->ifindex);
	check(!property_int(path,"Instance",&instance)&&instance==dev->incarnation,
		"the interface object publishes its registration incarnation");
	check(!property_int("/kernel/network/interfaces","Count",
		&interface_count_before)&&interface_count_before>0,
		"the interface root counts registered objects");
	check(!object_property(path,"Device",&info)&&
		ipcbus_view_type(info)==IPCBUS_TYPE_NULL,
		"an interface without a parent device publishes a null link");
	check(!object_property(path,"Info",&info)&&
		ipcbus_view_type(info)==IPCBUS_TYPE_MAP&&
		view_is_string(ipcbus_view_get(info,"name"),dev->name)&&
		view_is_string(ipcbus_view_get(info,"kind"),"ethernet"),
		"Info names the ethernet interface");
	{
		const void*address=ipcbus_view_blob(ipcbus_view_get(info,"address"),&len);
		int64_t index=-1,mtu=0;
		check(address&&len==ETH_ALEN&&!memcmp(address,initial_mac,len)&&
			ipcbus_view_int(ipcbus_view_get(info,"index"),&index)&&index==dev->ifindex&&
			ipcbus_view_int(ipcbus_view_get(info,"address_length"),&array_count)&&
			array_count==ETH_ALEN&&
			ipcbus_view_int(ipcbus_view_get(info,"mtu"),&mtu)&&mtu==1500&&
			network_object_flags(info,&flags)&&(flags&NETDEV_F_BROADCAST)&&
			ipcbus_view_is_null(ipcbus_view_get(info,"master"))&&
			ipcbus_view_is_null(ipcbus_view_get(info,"parent")),
			"Info carries index, network-order MAC, MTU, little-endian flags and topology");
	}
	check(!object_property(path,"Capabilities",&info)&&
		view_has_string(ipcbus_view_get(info,"properties"),"Info")&&
		view_has_string(ipcbus_view_get(info,"properties"),"Addresses")&&
		view_has_string(ipcbus_view_get(info,"methods"),"Snapshot")&&
		view_has_string(ipcbus_view_get(info,"methods"),"Configure")&&
		view_has_string(ipcbus_view_get(info,"channels"),"Changed"),
		"interface capabilities describe its members and Changed channel");

	r=network_object_list_page(1,NULL,0,&reply_len);
	if(check(!r,"read the first bounded interface page")){
		reply_view=ipcbus_view_root(reply,reply_len,NULL);
		ipcbus_view entries=ipcbus_view_get(reply_view,"entries");
		ipcbus_view next=ipcbus_view_get(reply_view,"next");
		const char*first;
		int64_t next_generation=0;
		const char*after=NULL;
		check(ipcbus_view_type(entries)==IPCBUS_TYPE_ARRAY&&
			ipcbus_view_count(entries)==1,
			"interface ListPage honors its one-row limit");
		first=ipcbus_view_string(ipcbus_view_get(ipcbus_view_at(entries,0),"path"),NULL);
		check(first!=NULL,"the first interface page names its row");
		if(first)strlcpy(first_path,first,sizeof(first_path));
		check(ipcbus_view_type(next)==IPCBUS_TYPE_MAP&&
			(after=ipcbus_view_string(ipcbus_view_get(next,"after"),NULL))!=NULL&&
			ipcbus_view_int(ipcbus_view_get(next,"generation"),&next_generation),
			"the first interface page returns a generation-bound cursor");
		r=after?network_object_list_page(1,after,next_generation,&reply_len):-1;
		if(!r){
			reply_view=ipcbus_view_root(reply,reply_len,NULL);
			entries=ipcbus_view_get(reply_view,"entries");
			const char*second=ipcbus_view_count(entries)?
				ipcbus_view_string(ipcbus_view_get(ipcbus_view_at(entries,0),"path"),NULL):NULL;
			if(second)strlcpy(second_path,second,sizeof(second_path));
			check(second&&strcmp(first_path,second_path)<0,
				"interface ListPage continuation is path ordered");
		}else{
			log_error("interface ListPage continuation: %d after=%s generation=%lld",
				r,after?after:"(null)",(long long)next_generation);
			check(false,"continue an interface ListPage cursor");
		}
	}
	check(!network_object_list_page(64,NULL,0,&reply_len),
		"read every interface page row");
	reply_view=ipcbus_view_root(reply,reply_len,NULL);
	ipcbus_view entries=ipcbus_view_get(reply_view,"entries");
	bool found=false;
	for(size_t i=0;i<ipcbus_view_count(entries);i++){
		ipcbus_view row=ipcbus_view_at(entries,i);
		const char*row_path=ipcbus_view_string(ipcbus_view_get(row,"path"),NULL);
		int64_t row_instance=0;
		if(row_path&&!strcmp(row_path,path)&&
		   ipcbus_view_int(ipcbus_view_get(row,"instance"),&row_instance)&&
		   row_instance==instance)found=true;
	}
	check(found,"ListPage finds the fixture by ifindex path and incarnation");
	check(ipcbus_view_int(ipcbus_view_get(reply_view,"generation"),&generation),
		"ListPage returns the registry generation");
	r=network_object_list_page(1,path,generation+1000,&reply_len);
	if(r!=EAGAIN)log_error("interface stale cursor: %d generation=%lld cursor=%lld",
		r,(long long)generation,(long long)(generation+1000));
	check(r==EAGAIN,
		"ListPage rejects a cursor from another registry generation");
	{
		ipcbus_writer w;
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"limit");ipcbus_write_int(&w,0);
		ipcbus_write_map_end(&w);
		check(network_object_method(0,"/kernel/network/interfaces",
			"ListPage",&w,&reply_len)==EINVAL,
			"ListPage rejects a zero row limit");
	}

	check(!ipcbus_kconn_create(0,&conn)&&
		!ipcbus_kconn_subscribe(conn,path,"Changed",0,&link_sub)&&
		!ipcbus_kconn_subscribe(conn,"/kernel/network/interfaces",
			"Changed",0,&root_sub),
		"subscribe to interface and collection Changed channels");
	drain(conn);
	check(!netdev_set_name(dev,renamed),
		"rename the registered network interface");
	check(!object_property(path,"Info",&info)&&
		view_is_string(ipcbus_view_get(info,"name"),renamed)&&
		!property_int(path,"Instance",&interface_count_after)&&
		interface_count_after==instance,
		"rename changes Info.name without changing the path or instance");
	if(link_sub)check(!recv_changed_name(conn,"Info",1000),
		"rename notifies the interface Changed channel");

	check(network_object_configure(path,1000,instance,true,true,
		false,0,false,NULL,0)==EACCES,
		"Configure rejects a non-root caller before mutation");
	check(network_object_configure(path,0,instance+1000,true,true,
		false,0,false,NULL,0)==ESTALE,
		"Configure rejects a stale interface incarnation");
	r=network_object_configure(path,0,instance,false,false,
		true,67,false,NULL,0);
	if(r!=ERANGE)log_error("interface low MTU: %d",r);
	check(r==ERANGE,
		"Configure rejects an MTU below the Linux minimum");
	check(network_object_configure(path,0,instance,false,false,
		false,0,false,NULL,0)==EINVAL,
		"Configure requires at least one mutation");
	fixture->fail_open=true;
	check(network_object_configure(path,0,instance,true,true,
		true,1400,true,changed_mac,sizeof(changed_mac))==EIO,
		"Configure reports a driver open failure");
	fixture->fail_open=false;
	check(!object_property(path,"Info",&info),
		"read interface state after a rolled back Configure");
	{
		const void*address=ipcbus_view_blob(ipcbus_view_get(info,"address"),&len);
		int64_t mtu=0;
		bool up=true;
		check(address&&len==ETH_ALEN&&!memcmp(address,initial_mac,len)&&
			ipcbus_view_int(ipcbus_view_get(info,"mtu"),&mtu)&&mtu==1500,
			"a failed Configure rolls the address and MTU back");
		check(!object_property(path,"State",&state)&&
			ipcbus_view_bool(ipcbus_view_get(state,"admin_up"),&up)&&!up,
			"a failed Configure rolls address and MTU back and remains down");
	}
	check(!network_object_configure(path,0,instance,true,true,
		true,1400,true,changed_mac,sizeof(changed_mac)),
		"Configure atomically applies MAC, MTU and administrative state");
	check(!object_property(path,"Info",&info),
		"read the configured interface state");
	{
		const void*address=ipcbus_view_blob(ipcbus_view_get(info,"address"),&len);
		int64_t mtu=0;
		bool up=false,carrier=false;
		check(address&&len==ETH_ALEN&&!memcmp(address,changed_mac,len)&&
			ipcbus_view_int(ipcbus_view_get(info,"mtu"),&mtu)&&mtu==1400,
			"Configure publishes the applied MAC and MTU");
		check(!object_property(path,"State",&state)&&
			ipcbus_view_bool(ipcbus_view_get(state,"admin_up"),&up)&&up&&
			ipcbus_view_bool(ipcbus_view_get(state,"carrier"),&carrier)&&carrier&&
			view_is_string(ipcbus_view_get(state,"operstate"),"up"),
			"Configure publishes the applied MAC, MTU and link state");
	}
	if(link_sub){
		check(!recv_changed_name(conn,"Info",1000),
			"Configure notifies Info changes");
		check(!recv_changed_name(conn,"State",1000),
			"Configure notifies State changes");
	}

	check(!object_property(path,"Addresses",&summary)&&
		ipcbus_view_int(ipcbus_view_get(summary,"count"),&address_count),
		"read the interface address summary");
	array_count=address_count;
	check(network_object_address(path,1000,"AddAddress",instance,4,
		&address4,sizeof(address4),24,false,0)==EACCES,
		"AddAddress rejects a non-root caller");
	check(!network_object_address(path,0,"AddAddress",instance,4,
		&address4,sizeof(address4),24,false,0),
		"AddAddress inserts a network-order IPv4 address");
	check(network_object_address(path,0,"AddAddress",instance,4,
		&address4,sizeof(address4),24,false,0)==EADDRINUSE,
		"AddAddress reports a duplicate IPv4 address");
	check(ipv4_address_get_exact(dev,address4,&info4)==0&&
		info4.prefix_length==24&&info4.address==address4,
		"the address action uses the ioctl IPv4 address core");
	check(!network_object_address(path,0,"AddAddress",instance,6,
		&address6,sizeof(address6),64,true,
		system_sample_ns()+10*UINT64_C(1000000000)),
		"AddAddress accepts an absolute IPv6 valid lifetime");
	check(ipv6_address_get_exact(dev,&address6,&info6)==0&&
		info6.prefix_length==64&&info6.valid_lifetime>0&&
		info6.preferred_lifetime>0&&
		info6.preferred_lifetime<=info6.valid_lifetime,
		"an IPv6 valid lifetime without a preferred one uses the same deadline");
	check(network_object_address(path,0,"AddAddress",instance,6,
		&address6,sizeof(address6),64,false,0)==EADDRINUSE,
		"AddAddress reports a duplicate IPv6 address");
	check(!object_property(path,"Addresses",&summary)&&
		ipcbus_view_int(ipcbus_view_get(summary,"count"),&address_count)&&
		address_count==array_count+2,
		"the address summary counts IPv4 and IPv6 rows");
	if(link_sub)check(!recv_changed_name(conn,"Addresses",1000),
		"address mutations notify the interface Changed channel");
	check(!property_int(path,"Generation",&generation),
		"read the link generation for a bulk snapshot");
	r=network_object_snapshot(path,0,instance,false,generation,&reply_len);
	check(!r,
		"Snapshot accepts the common request without an instance");
	if(!r){
		int32_t fds[1]={-1};
		ipcbus_fdset fdset={.fds=fds,.count=1};
		reply_view=ipcbus_view_root(reply,reply_len,&fdset);
		int64_t schema=0,reply_instance=0,reply_generation=0,sample=0;
		check(ipcbus_view_int(ipcbus_view_get(reply_view,"schema_version"),&schema)&&schema==1&&
			ipcbus_view_int(ipcbus_view_get(reply_view,"instance"),&reply_instance)&&
			reply_instance==instance&&
			ipcbus_view_int(ipcbus_view_get(reply_view,"generation"),&reply_generation)&&
			reply_generation==generation&&
			ipcbus_view_int(ipcbus_view_get(reply_view,"sample_ns"),&sample)&&sample>=0&&
			view_is_string(ipcbus_view_get(reply_view,"encoding"),"ipcbus-value")&&
			ipcbus_view_shm(ipcbus_view_get(reply_view,"value"),&shm)&&!shm.writable&&
			shm.size>0,
			"Addresses Snapshot returns a read-only SHM value with identity and generation");
	}
	check(network_object_snapshot(path,0,instance+1000,true,generation,
		&reply_len)==ESTALE,
		"Addresses Snapshot rejects a stale incarnation");
	check(network_object_snapshot(path,0,instance,true,generation+1,
		&reply_len)==EAGAIN,
		"Addresses Snapshot rejects a stale generation");
	{
		ipcbus_writer w;
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"property");ipcbus_write_string(&w,"Info");
		ipcbus_write_map_end(&w);
		check(network_object_method(0,path,"Snapshot",&w,&reply_len)==EOPNOTSUPP,
			"Snapshot refuses a non-bulk property");
	}
	check(identity_method(path,"Snapshot",NULL,0,&reply_len)==EINVAL,
		"Snapshot requires its property request");

	check(!object_property(path,"Statistics",&statistics)&&
		ipcbus_view_type(statistics)==IPCBUS_TYPE_MAP&&
		ipcbus_view_get(statistics,"sample_ns").at&&
		ipcbus_view_get(statistics,"rx_bytes").at&&
		ipcbus_view_get(statistics,"rx_packets").at&&
		ipcbus_view_get(statistics,"rx_errors").at&&
		ipcbus_view_get(statistics,"rx_dropped").at&&
		ipcbus_view_get(statistics,"tx_bytes").at&&
		ipcbus_view_get(statistics,"tx_packets").at&&
		ipcbus_view_get(statistics,"tx_errors").at&&
		ipcbus_view_get(statistics,"tx_dropped").at,
		"Statistics publishes the complete Linux counter shape");
	check(!object_property(path,"Dhcp",&dhcp)&&
		view_is_string(ipcbus_view_get(dhcp,"state"),"disabled")&&
		ipcbus_view_is_null(ipcbus_view_get(dhcp,"lease_until_ns"))&&
		ipcbus_view_is_null(ipcbus_view_get(dhcp,"address"))&&
		ipcbus_view_is_null(ipcbus_view_get(dhcp,"router"))&&
		ipcbus_view_type(ipcbus_view_get(dhcp,"dns"))==IPCBUS_TYPE_ARRAY&&
		!ipcbus_view_count(ipcbus_view_get(dhcp,"dns")),
		"Dhcp publishes disabled state without invented lease data");

	check(network_object_address(path,0,"RemoveAddress",instance,4,
		&address4,sizeof(address4),16,false,0)==ENOENT,
		"RemoveAddress requires the installed prefix");
	check(!network_object_address(path,0,"RemoveAddress",instance,4,
		&address4,sizeof(address4),24,false,0),
		"RemoveAddress deletes the IPv4 address from the shared core");
	check(network_object_address(path,0,"RemoveAddress",instance,4,
		&address4,sizeof(address4),24,false,0)==ENOENT,
		"RemoveAddress reports an address that is already gone");
	check(!network_object_address(path,0,"RemoveAddress",instance,6,
		&address6,sizeof(address6),64,false,0),
		"RemoveAddress deletes the IPv6 address from the shared core");
	check(ipv4_address_get_exact(dev,address4,&info4)==EADDRNOTAVAIL&&
		ipv6_address_get_exact(dev,&address6,&info6)==EADDRNOTAVAIL,
		"RemoveAddress leaves no address behind in the ioctl core");

	check(!netdev_unregister(dev),
		"unregister the network interface object fixture");
	if(root_sub)check(!recv_changed_name(conn,"Count",1000),
		"interface removal notifies the collection Count");
	check(!property_int("/kernel/network/interfaces","Count",
		&interface_count_after)&&interface_count_after==interface_count_before-1,
		"interface removal decrements the collection count");
	check(ipcbus_kproperty_get(path,"Instance",value,sizeof(value),&len,NULL)==ENOENT,
		"interface removal deletes the leaf objects");
	check(identity_method(path,"Snapshot",NULL,0,&reply_len)==ENOENT,
		"a removed interface no longer accepts Snapshot calls");
out:
	if(link_sub)ipcbus_ksub_destroy(link_sub);
	if(root_sub)ipcbus_ksub_destroy(root_sub);
	if(conn)ipcbus_kconn_destroy(conn);
	if(dev){
		if(dev->registered)(void)netdev_unregister(dev);
		netdev_put(dev);
	}
}

static int ipcbus_network_interfaces_selftest(void){
	passed=failed=0;
	network_interface_object_tests();
	log_info("IPCBUS network interface self test done: %u passed, %u failed",
		passed,failed);
	return failed?-1:0;
}

REGISTER_DRIVER_SELFTEST(ipcbus_network_interfaces,"ipcbus-network-interfaces",
	"IPCBUS network interface objects",ipcbus_network_interfaces_selftest,
	SELFTEST_DEFAULT);

static void network_route_object_tests(void){
	static const uint8_t mac[ETH_ALEN]={0x02,0,0,0,0,0x71};
	const struct in6_addr route6_destination={
		.s6_addr={0x20,0x01,0x0d,0xb8,0,2,0,0,0,0,0,0,0,0,0,0},
	};
	const struct in6_addr route6_unreachable={
		.s6_addr={0x20,0x01,0x0d,0xb8,0,9,0,0,0,0,0,0,0,0,0,0},
	};
	const struct in6_addr address6={
		.s6_addr={0x20,0x01,0x0d,0xb8,0,1,0,0,0,0,0,0,0,0,0,1},
	};
	const struct in6_addr gateway6={
		.s6_addr={0xfe,0x80,0,0,0,0,0,0,0,0,0,0,0,0,0,1},
	};
	const struct in6_addr bad_gateway6={
		.s6_addr={0x20,0x01,0x0d,0xb8,0,2,0,0,0,0,0,0,0,0,0,1},
	};
	uint32_t source4=htonl(0xc000020aU);
	uint32_t mask4=htonl(0xffffff00U);
	uint32_t broadcast4=htonl(0xc00002ffU);
	uint32_t route4=htonl(0xc6336400U);
	uint32_t route4_other=htonl(0xc6120100U);
	uint32_t bad_gateway4=htonl(0xcb007101U);
	net_device*dev=NULL;
	network_object_fixture*fixture;
	ipcbus_kconn*conn=NULL;
	ipcbus_ksub*sub=NULL;
	ipcbus_view summary,reply_view;
	ipcbus_shm_ref shm={0};
	char expected4[16]={0},expected6[33]={0};
	text_buffer text={0};
	size_t reply_len=0;
	int64_t count_before=0,count_after=0,generation=0;
	int r;

	dev=netdev_alloc(sizeof(*fixture),"ipbroute%d",&network_object_ops);
	check(dev!=NULL,"allocate a route object fixture");
	if(!dev)return;
	fixture=netdev_priv(dev);
	dev->type=ARPHRD_ETHER;
	dev->addr_len=ETH_ALEN;
	dev->mtu=1500;
	dev->flags=NETDEV_F_BROADCAST|NETDEV_F_MULTICAST|NETDEV_F_NOARP;
	memcpy(dev->dev_addr,mac,sizeof(mac));
	if(!check(!netdev_register(dev),
		"register the route object fixture interface"))goto out;
	check(!ipv4_address_add(dev,source4,mask4,broadcast4)&&
		!ipv6_address_add(dev,&address6,64,IPV6_ADDRESS_F_PERMANENT,
		IPV6_LIFETIME_FOREVER,IPV6_LIFETIME_FOREVER)&&
		!ipv6_link_local_ensure(dev),
		"seed the route fixture with IPv4 and IPv6 addresses");
	check(!object_property("/kernel/network/routes","Entries",&summary)&&
		ipcbus_view_type(summary)==IPCBUS_TYPE_MAP&&
		ipcbus_view_int(ipcbus_view_get(summary,"count"),&count_before)&&
		ipcbus_view_int(ipcbus_view_get(summary,"generation"),&generation),
		"route Entries publishes count and generation");
	check(!object_property("/kernel/network/routes","Capabilities",&summary)&&
		view_has_string(ipcbus_view_get(summary,"methods"),"Snapshot")&&
		view_has_string(ipcbus_view_get(summary,"methods"),"Add")&&
		view_has_string(ipcbus_view_get(summary,"methods"),"Delete")&&
		view_has_string(ipcbus_view_get(summary,"channels"),"Changed"),
		"route capabilities describe snapshots, mutations and Changed");
	check(!ipcbus_kconn_create(0,&conn)&&
		!ipcbus_kconn_subscribe(conn,"/kernel/network/routes","Changed",
		0,&sub),"subscribe to route Changed events");
	drain(conn);

	check(network_route_mutate(1000,"Add",dev->name,4,&route4,
		sizeof(route4),24,NULL,0,0,254,"static",false,0)==EACCES,
		"route Add rejects a non-root caller");
	check(!network_route_mutate(0,"Add",dev->name,4,&route4,
		sizeof(route4),24,NULL,0,0,254,"static",false,0),
		"add an IPv4 route through the object tree");
	check(network_route_mutate(0,"Add",dev->name,4,&route4,
		sizeof(route4),24,NULL,0,0,254,"static",false,0)==EEXIST,
		"route Add reports an existing IPv4 route");
	check(!network_route_mutate(0,"Add",dev->name,4,&route4,
		sizeof(route4),24,NULL,0,5,254,"static",false,0),
		"a different IPv4 metric is a distinct route");
	check(!network_route_mutate(0,"Delete",dev->name,4,&route4,
		sizeof(route4),24,NULL,0,5,254,"static",false,0),
		"route Delete matches the IPv4 metric");
	check(!network_route_mutate(0,"Delete",dev->name,4,&route4,
		sizeof(route4),24,NULL,0,0,254,"static",false,0),
		"the zero-metric IPv4 route remains after the metric-safe delete");
	check(network_route_mutate(0,"Delete",dev->name,4,&route4,
		sizeof(route4),24,NULL,0,0,254,"static",false,0)==ENOENT,
		"route Delete reports a missing IPv4 route as ENOENT");
	r=network_route_mutate(0,"Add",dev->name,4,&route4,
		sizeof(route4),24,NULL,0,0,254,"static",false,0);
	if(r)log_error("restore route: %d",r);
	check(!r,"restore the IPv4 route for snapshot and proc checks");
	if(sub)check(!recv_changed_name(conn,"Generation",1000),
		"route mutation notifies Changed with Generation");
	check(!object_property("/kernel/network/routes","Entries",&summary)&&
		ipcbus_view_int(ipcbus_view_get(summary,"count"),&count_after)&&
		count_after==count_before+1&&
		ipcbus_view_int(ipcbus_view_get(summary,"generation"),&generation)&&
		generation>0,"route Entries counts the new IPv4 route");

	snprintf(expected4,sizeof(expected4),"%08x",(unsigned)route4);
	check(!build_net_route(&text)&&text.data&&
		strstr(text.data,dev->name)&&strstr(text.data,expected4),
		"proc/net/route renders the same IPv4 route");
	free(text.data);text=(text_buffer){0};

	check(!network_route_mutate(0,"Add",dev->name,6,
		&route6_destination,sizeof(route6_destination),64,
		&gateway6,sizeof(gateway6),0,254,"static",false,0),
		"add an IPv6 route with a reachable gateway");
	check(network_route_mutate(0,"Add",dev->name,6,
		&route6_destination,sizeof(route6_destination),64,
		&gateway6,sizeof(gateway6),0,254,"static",false,0)==EEXIST,
		"route Add reports an existing IPv6 route");
	for(size_t i=0;i<sizeof(route6_destination.s6_addr);i++)
		snprintf(expected6+i*2,sizeof(expected6)-i*2,"%02x",
			route6_destination.s6_addr[i]);
	check(!build_net_ipv6_route(&text)&&text.data&&
		strstr(text.data,dev->name)&&strstr(text.data,expected6),
		"proc/net/ipv6_route renders the same IPv6 route");
	free(text.data);text=(text_buffer){0};
	check(!object_property("/kernel/network/routes","Entries",&summary)&&
		ipcbus_view_int(ipcbus_view_get(summary,"count"),&count_after)&&
		count_after==count_before+2,
		"route Entries counts both address families");

	check(network_route_mutate(0,"Add",dev->name,4,&route4_other,
		sizeof(route4_other),24,NULL,0,0,100,"static",false,0)==
		EOPNOTSUPP,"route Add rejects an unimplemented table");
	check(network_route_mutate(0,"Add",dev->name,4,&route4_other,
		sizeof(route4_other),24,NULL,0,0,254,"bogus",false,0)==
		EOPNOTSUPP,"route Add rejects an unknown protocol");
	check(network_route_mutate(0,"Add",dev->name,4,&route4_other,
		sizeof(route4_other),24,&bad_gateway4,sizeof(bad_gateway4),0,
		254,"static",false,0)==ENETUNREACH,
		"route Add reports an unreachable IPv4 gateway");
	check(network_route_mutate(0,"Add",dev->name,6,
		&route6_unreachable,sizeof(route6_unreachable),64,
		&bad_gateway6,sizeof(bad_gateway6),0,254,"static",false,0)==
		ENETUNREACH,"route Add reports an unreachable IPv6 gateway");
	check(network_route_bad_flags(4,&route4_other,sizeof(route4_other),
		24,dev->name)==EINVAL,
		"route Add requires flags as eight little-endian bytes");

	check(!object_property("/kernel/network/routes","Entries",&summary)&&
		ipcbus_view_int(ipcbus_view_get(summary,"generation"),&generation),
		"read the route generation for a bulk snapshot");
	r=network_route_snapshot(0,generation,&reply_len);
	if(check(!r,"route Snapshot returns a sealed Entries value")){
		int32_t fds[1]={-1};
		ipcbus_fdset fdset={.fds=fds,.count=1};
		int64_t schema=0,reply_instance=0,reply_generation=0,sample=0;
		reply_view=ipcbus_view_root(reply,reply_len,&fdset);
		check(ipcbus_view_int(ipcbus_view_get(reply_view,"schema_version"),
			&schema)&&schema==1&&
			ipcbus_view_int(ipcbus_view_get(reply_view,"instance"),
			&reply_instance)&&reply_instance==1&&
			ipcbus_view_int(ipcbus_view_get(reply_view,"generation"),
			&reply_generation)&&reply_generation==generation&&
			ipcbus_view_int(ipcbus_view_get(reply_view,"sample_ns"),
			&sample)&&sample>=0&&
			view_is_string(ipcbus_view_get(reply_view,"encoding"),
			"ipcbus-value")&&
			ipcbus_view_shm(ipcbus_view_get(reply_view,"value"),&shm)&&
			!shm.writable&&shm.size>0,
			"route Snapshot carries identity, generation and read-only SHM");
	}
	check(network_route_snapshot(0,generation+1,&reply_len)==EAGAIN,
		"route Snapshot rejects a stale generation");
	{
		ipcbus_writer w;
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"property");ipcbus_write_string(&w,"Info");
		ipcbus_write_map_end(&w);
		check(network_object_method(0,"/kernel/network/routes","Snapshot",
			&w,&reply_len)==EOPNOTSUPP,
			"route Snapshot refuses a non-bulk property");
	}

	check(!network_route_mutate(0,"Delete",dev->name,6,
		&route6_destination,sizeof(route6_destination),64,
		&gateway6,sizeof(gateway6),0,254,"static",false,0),
		"delete the IPv6 route");
	check(network_route_mutate(0,"Delete",dev->name,6,
		&route6_destination,sizeof(route6_destination),64,
		&gateway6,sizeof(gateway6),0,254,"static",false,0)==ENOENT,
		"route Delete reports a missing IPv6 route as ENOENT");
	check(!network_route_mutate(0,"Delete",dev->name,4,&route4,
		sizeof(route4),24,NULL,0,0,254,"static",false,0),
		"delete the IPv4 route");
	check(!object_property("/kernel/network/routes","Entries",&summary)&&
		ipcbus_view_int(ipcbus_view_get(summary,"count"),&count_after)&&
		count_after==count_before,
		"route deletion restores the initial entry count");
	check(!netdev_unregister(dev),
		"unregister the route object fixture interface");
	check(!network_route_interface_count(dev->name),
		"interface removal leaves no route object rows behind");
out:
	free(text.data);
	if(sub)ipcbus_ksub_destroy(sub);
	if(conn)ipcbus_kconn_destroy(conn);
	if(dev){
		if(dev->registered)(void)netdev_unregister(dev);
		netdev_put(dev);
	}
}

static int ipcbus_network_routes_selftest(void){
	passed=failed=0;
	network_route_object_tests();
	log_info("IPCBUS network route self test done: %u passed, %u failed",
		passed,failed);
	return failed?-1:0;
}

REGISTER_DRIVER_SELFTEST(ipcbus_network_routes,"ipcbus-network-routes",
	"IPCBUS network route objects",ipcbus_network_routes_selftest,
	SELFTEST_DEFAULT);

static void network_neighbor_object_tests(void){
	static const uint8_t mac4[ETH_ALEN]={0x02,0,0,0,0,0x81};
	static const uint8_t mac6[ETH_ALEN]={0x02,0,0,0,0,0x82};
	static const uint8_t mac_bad[ETH_ALEN]={0x02,0,0,0,0,0x83};
	const struct in6_addr address6={
		.s6_addr={0xfe,0x80,0,0,0,0,0,0,0,0,0,0,0,0,0,2},
	};
	uint32_t address4=htonl(0x0a141e28U);
	uint32_t address4_other=htonl(0x0a141e29U);
	net_device*dev=NULL;
	network_object_fixture*fixture;
	ipcbus_kconn*conn=NULL;
	ipcbus_ksub*sub=NULL;
	ipcbus_view summary,reply_view;
	ipcbus_shm_ref shm={0};
	text_buffer text={0};
	size_t reply_len=0;
	int64_t count_before=0,count_after=0,generation=0;
	int r;

	dev=netdev_alloc(sizeof(*fixture),"ipbneigh%d",&network_object_ops);
	check(dev!=NULL,"allocate a neighbor object fixture");
	if(!dev)return;
	fixture=netdev_priv(dev);
	dev->type=ARPHRD_ETHER;
	dev->addr_len=ETH_ALEN;
	dev->mtu=1500;
	dev->flags=NETDEV_F_BROADCAST|NETDEV_F_MULTICAST|NETDEV_F_NOARP;
	memcpy(dev->dev_addr,mac4,sizeof(mac4));
	if(!check(!netdev_register(dev),
		"register the neighbor object fixture interface"))goto out;
	check(!object_property("/kernel/network/neighbors","Entries",&summary)&&
		ipcbus_view_type(summary)==IPCBUS_TYPE_MAP&&
		ipcbus_view_int(ipcbus_view_get(summary,"count"),&count_before)&&
		ipcbus_view_int(ipcbus_view_get(summary,"generation"),&generation),
		"neighbor Entries publishes count and generation");
	check(!object_property("/kernel/network/neighbors","Capabilities",
		&summary)&&
		view_has_string(ipcbus_view_get(summary,"methods"),"Snapshot")&&
		view_has_string(ipcbus_view_get(summary,"methods"),"Add")&&
		view_has_string(ipcbus_view_get(summary,"methods"),"Delete")&&
		view_has_string(ipcbus_view_get(summary,"methods"),"Flush")&&
		view_has_string(ipcbus_view_get(summary,"channels"),"Changed"),
		"neighbor capabilities describe snapshots, actions and Changed");
	check(!ipcbus_kconn_create(0,&conn)&&
		!ipcbus_kconn_subscribe(conn,"/kernel/network/neighbors","Changed",
		0,&sub),"subscribe to neighbor Changed events");
	drain(conn);

	check(network_neighbor_mutate(1000,"Add",dev->name,4,&address4,
		sizeof(address4),mac4,"reachable",false,0)==EACCES,
		"neighbor Add rejects a non-root caller");
	check(!network_neighbor_mutate(0,"Add",dev->name,4,&address4,
		sizeof(address4),mac4,"reachable",false,0),
		"add an IPv4 neighbor through the object tree");
	check(network_neighbor_mutate(0,"Add",dev->name,4,&address4,
		sizeof(address4),mac4,"reachable",false,0)==EEXIST,
		"neighbor Add reports an existing IPv4 neighbor");
	check(!network_neighbor_mutate(0,"Add",dev->name,6,&address6,
		sizeof(address6),mac6,"permanent",false,0),
		"add an IPv6 neighbor through the object tree");
	check(network_neighbor_mutate(0,"Add",dev->name,6,&address6,
		sizeof(address6),mac6,"permanent",false,0)==EEXIST,
		"neighbor Add reports an existing IPv6 neighbor");
	if(sub)check(!recv_changed_name(conn,"Generation",1000),
		"neighbor mutation notifies Changed with Generation");
	check(!object_property("/kernel/network/neighbors","Entries",&summary)&&
		ipcbus_view_int(ipcbus_view_get(summary,"count"),&count_after)&&
		count_after==count_before+2&&
		ipcbus_view_int(ipcbus_view_get(summary,"generation"),&generation)&&
		generation>0,"neighbor Entries counts both address families");

	check(!build_net_arp(&text)&&text.data&&
		strstr(text.data,dev->name)&&strstr(text.data,"10.20.30.40")&&
		strstr(text.data,"02:00:00:00:00:81"),
		"proc/net/arp renders the same IPv4 neighbor");
	free(text.data);text=(text_buffer){0};

	check(network_neighbor_mutate(0,"Add",dev->name,4,&address4_other,
		sizeof(address4_other),NULL,"reachable",false,0)==EINVAL,
		"neighbor Add requires a link address");
	check(network_neighbor_mutate(0,"Add",dev->name,4,&address4_other,
		sizeof(address4_other),mac4,"bogus",false,0)==EOPNOTSUPP,
		"neighbor Add rejects an unknown state");
	check(network_neighbor_mutate(0,"Add",dev->name,4,&address4_other,
		sizeof(address4_other),mac4,"reachable",true,0x1000)==EOPNOTSUPP,
		"neighbor Add rejects unknown flag bits");
	check(network_neighbor_bad_flags(4,&address4_other,
		sizeof(address4_other),dev->name,mac4)==EINVAL,
		"neighbor Add requires flags as eight little-endian bytes");

	check(!object_property("/kernel/network/neighbors","Entries",&summary)&&
		ipcbus_view_int(ipcbus_view_get(summary,"generation"),&generation),
		"read the neighbor generation for a bulk snapshot");
	r=network_neighbor_snapshot(0,generation,&reply_len);
	if(check(!r,"neighbor Snapshot returns a sealed Entries value")){
		int32_t fds[1]={-1};
		ipcbus_fdset fdset={.fds=fds,.count=1};
		int64_t schema=0,reply_instance=0,reply_generation=0,sample=0;
		reply_view=ipcbus_view_root(reply,reply_len,&fdset);
		check(ipcbus_view_int(ipcbus_view_get(reply_view,"schema_version"),
			&schema)&&schema==1&&
			ipcbus_view_int(ipcbus_view_get(reply_view,"instance"),
			&reply_instance)&&reply_instance==1&&
			ipcbus_view_int(ipcbus_view_get(reply_view,"generation"),
			&reply_generation)&&reply_generation==generation&&
			ipcbus_view_int(ipcbus_view_get(reply_view,"sample_ns"),
			&sample)&&sample>=0&&
			view_is_string(ipcbus_view_get(reply_view,"encoding"),
			"ipcbus-value")&&
			ipcbus_view_shm(ipcbus_view_get(reply_view,"value"),&shm)&&
			!shm.writable&&shm.size>0,
			"neighbor Snapshot carries identity, generation and SHM");
	}
	check(network_neighbor_snapshot(0,generation+1,&reply_len)==EAGAIN,
		"neighbor Snapshot rejects a stale generation");
	{
		ipcbus_writer w;
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"property");ipcbus_write_string(&w,"Info");
		ipcbus_write_map_end(&w);
		check(network_object_method(0,"/kernel/network/neighbors",
			"Snapshot",&w,&reply_len)==EOPNOTSUPP,
			"neighbor Snapshot refuses a non-bulk property");
	}

	check(network_neighbor_mutate(0,"Delete",dev->name,4,&address4,
		sizeof(address4),mac_bad,NULL,false,0)==ENOENT,
		"neighbor Delete matches the link address");
	check(!network_neighbor_mutate(0,"Delete",dev->name,4,&address4,
		sizeof(address4),mac4,NULL,false,0),
		"delete the IPv4 neighbor");
	check(network_neighbor_mutate(0,"Delete",dev->name,4,&address4,
		sizeof(address4),mac4,NULL,false,0)==ENOENT,
		"neighbor Delete reports a missing IPv4 neighbor");
	check(!network_neighbor_mutate(0,"Delete",dev->name,6,&address6,
		sizeof(address6),NULL,"permanent",false,0),
		"delete the IPv6 neighbor by state");
	check(network_neighbor_mutate(0,"Delete",dev->name,6,&address6,
		sizeof(address6),NULL,NULL,false,0)==ENOENT,
		"neighbor Delete reports a missing IPv6 neighbor");
	check(!object_property("/kernel/network/neighbors","Entries",&summary)&&
		ipcbus_view_int(ipcbus_view_get(summary,"count"),&count_after)&&
		count_after==count_before,
		"neighbor deletion restores the initial entry count");

	check(!network_neighbor_mutate(0,"Add",dev->name,4,&address4,
		sizeof(address4),mac4,"reachable",false,0)&&
		!network_neighbor_mutate(0,"Add",dev->name,6,&address6,
		sizeof(address6),mac6,"permanent",false,0),
		"add IPv4 and IPv6 neighbors for flush checks");
	check(network_neighbor_flush(1000,dev->name,0)==EACCES,
		"neighbor Flush rejects a non-root caller");
	check(!network_neighbor_flush(0,dev->name,4)&&
		network_neighbor_count(dev->name)==1,
		"neighbor Flush removes only the selected family");
	check(!network_neighbor_flush(0,dev->name,6)&&
		network_neighbor_count(dev->name)==0,
		"neighbor Flush removes the remaining family");

	check(!network_neighbor_mutate(0,"Add",dev->name,4,&address4,
		sizeof(address4),mac4,"reachable",false,0)&&
		!network_neighbor_mutate(0,"Add",dev->name,6,&address6,
		sizeof(address6),mac6,"permanent",false,0)&&
		network_neighbor_count(dev->name)==2,
		"seed neighbors before removing the interface");
	check(!netdev_unregister(dev),
		"unregister the neighbor object fixture interface");
	check(!network_neighbor_count(dev->name)&&
		!object_property("/kernel/network/neighbors","Entries",&summary)&&
		ipcbus_view_int(ipcbus_view_get(summary,"count"),&count_after)&&
		count_after==count_before,
		"interface removal leaves no neighbor rows behind");
out:
	free(text.data);
	if(sub)ipcbus_ksub_destroy(sub);
	if(conn)ipcbus_kconn_destroy(conn);
	if(dev){
		if(dev->registered)(void)netdev_unregister(dev);
		netdev_put(dev);
	}
}

static int ipcbus_network_neighbors_selftest(void){
	passed=failed=0;
	network_neighbor_object_tests();
	log_info("IPCBUS network neighbor self test done: %u passed, %u failed",
		passed,failed);
	return failed?-1:0;
}

REGISTER_DRIVER_SELFTEST(ipcbus_network_neighbors,"ipcbus-network-neighbors",
	"IPCBUS network neighbor objects",ipcbus_network_neighbors_selftest,
	SELFTEST_DEFAULT);

static __attribute__((noinline)) int network_socket_snapshot(
	uid_t uid,int64_t generation,size_t*reply_len
){
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"property");ipcbus_write_string(&w,"Entries");
	if(generation>=0){
		ipcbus_write_key(&w,"generation");
		ipcbus_write_int(&w,generation);
	}
	ipcbus_write_map_end(&w);
	return network_object_method(uid,"/kernel/network/sockets","Snapshot",
		&w,reply_len);
}

static void network_socket_object_tests(void){
	struct sockaddr_in in4;
	struct sockaddr_in6 in6;
	socket_address address,local;
	file*tcp_file=NULL,*udp6_file=NULL,*udp4_file=NULL;
	socket*tcp_sock=NULL,*udp6_sock=NULL,*udp4_sock=NULL;
	ipcbus_kconn*conn=NULL;
	ipcbus_ksub*sub=NULL;
	ipcbus_view summary,reply_view;
	ipcbus_shm_ref shm={0};
	text_buffer text={0};
	tcp_socket_info*tcp=NULL;
	udp_socket_info*udp=NULL;
	size_t reply_len=0,written=0,total=0,udp_written=0,udp_total=0;
	size_t tcp_capacity=0,udp_capacity=0;
	int64_t count_before=0,count_after=0,generation=0;
	uint16_t tcp_port=0,udp6_port=0,udp4_port=0;
	char porthex[8];
	bool found;
	int r;

	check(!object_property("/kernel/network/sockets","Entries",&summary)&&
		ipcbus_view_type(summary)==IPCBUS_TYPE_MAP&&
		ipcbus_view_int(ipcbus_view_get(summary,"count"),&count_before)&&
		ipcbus_view_int(ipcbus_view_get(summary,"generation"),&generation),
		"socket Entries publishes count and generation");
	check(!object_property("/kernel/network/sockets","Capabilities",&summary)&&
		view_has_string(ipcbus_view_get(summary,"methods"),"Snapshot")&&
		!view_has_string(ipcbus_view_get(summary,"methods"),"Add")&&
		view_has_string(ipcbus_view_get(summary,"channels"),"Changed"),
		"socket capabilities are read-only with Changed");
	check(!ipcbus_kconn_create(0,&conn)&&
		!ipcbus_kconn_subscribe(conn,"/kernel/network/sockets","Changed",
		0,&sub),"subscribe to socket Changed events");
	drain(conn);

	memzero(&in4,sizeof(in4));
	in4.sin_family=AF_INET;
	in4.sin_port=0;
	in4.sin_addr.s_addr=0;
	memzero(&address,sizeof(address));
	address.length=sizeof(in4);
	memcpy(address.data,&in4,sizeof(in4));
	check(!socket_create_file(AF_INET,SOCK_STREAM,0,&tcp_file),
		"create a TCP IPv4 listener socket");
	if(tcp_file){
		tcp_sock=socket_from_file(tcp_file);
		check(tcp_sock&&!socket_bind(tcp_sock,&address)&&
			!socket_listen(tcp_sock,4),
			"bind and listen on the TCP IPv4 socket");
		if(tcp_sock)tcp_sock->uid=1234;
		if(tcp_sock&&!socket_getname(tcp_sock,&local,false)&&
		   local.length>=sizeof(in4)){
			memcpy(&in4,local.data,sizeof(in4));
			tcp_port=ntohs(in4.sin_port);
		}
	}

	memzero(&in6,sizeof(in6));
	in6.sin6_family=AF_INET6;
	in6.sin6_port=0;
	memzero(&address,sizeof(address));
	address.length=sizeof(in6);
	memcpy(address.data,&in6,sizeof(in6));
	check(!socket_create_file(AF_INET6,SOCK_DGRAM,0,&udp6_file),
		"create a UDP IPv6 socket");
	if(udp6_file){
		udp6_sock=socket_from_file(udp6_file);
		check(udp6_sock&&!socket_bind(udp6_sock,&address),
			"bind the UDP IPv6 socket");
		if(udp6_sock&&!socket_getname(udp6_sock,&local,false)&&
		   local.length>=sizeof(in6)){
			memcpy(&in6,local.data,sizeof(in6));
			udp6_port=ntohs(in6.sin6_port);
		}
	}

	memzero(&in4,sizeof(in4));
	in4.sin_family=AF_INET;
	in4.sin_port=0;
	in4.sin_addr.s_addr=0;
	memzero(&address,sizeof(address));
	address.length=sizeof(in4);
	memcpy(address.data,&in4,sizeof(in4));
	check(!socket_create_file(AF_INET,SOCK_DGRAM,0,&udp4_file),
		"create a UDP IPv4 socket");
	if(udp4_file){
		udp4_sock=socket_from_file(udp4_file);
		check(udp4_sock&&!socket_bind(udp4_sock,&address),
			"bind the UDP IPv4 socket");
		if(udp4_sock&&!socket_getname(udp4_sock,&local,false)&&
		   local.length>=sizeof(in4)){
			memcpy(&in4,local.data,sizeof(in4));
			udp4_port=ntohs(in4.sin_port);
		}
	}

	if(sub)check(!recv_changed_name(conn,"Generation",1000),
		"socket lifecycle notifies Changed with Generation");
	check(!object_property("/kernel/network/sockets","Entries",&summary)&&
		ipcbus_view_int(ipcbus_view_get(summary,"count"),&count_after)&&
		count_after==count_before+3&&
		ipcbus_view_int(ipcbus_view_get(summary,"generation"),&generation),
		"socket Entries counts the bound TCP and UDP sockets");

	check(!tcp_socket_snapshot(AF_INET,NULL,0,&written,&total)&&
		total>=1,
		"TCP IPv4 snapshot reports the listener");
	tcp_capacity=total;
	tcp=calloc(tcp_capacity,sizeof(*tcp));
	if(tcp&&!tcp_socket_snapshot(AF_INET,tcp,tcp_capacity,&written,&total)){
		found=false;
		for(size_t i=0;i<written;i++)
			if(tcp[i].uid==1234&&
			   ntohs(tcp[i].flow.local.port)==tcp_port)found=true;
		check(found,"TCP snapshot keeps the owner uid and bound port");
	}
	free(tcp);tcp=NULL;
	check(!udp_socket_snapshot(AF_INET,NULL,0,&udp_written,&udp_total)&&
		udp_total>=1,
		"UDP IPv4 snapshot reports the bound socket");
	udp_capacity=udp_total;
	udp=calloc(udp_capacity,sizeof(*udp));
	if(udp&&!udp_socket_snapshot(AF_INET,udp,udp_capacity,&udp_written,
	   &udp_total)){
		found=false;
		for(size_t i=0;i<udp_written;i++)
			if(ntohs(udp[i].flow.local.port)==udp4_port)found=true;
		check(found,"UDP snapshot keeps the bound port");
	}
	free(udp);udp=NULL;

	snprintf(porthex,sizeof(porthex),"%04X",(unsigned)tcp_port);
	check(!build_net_tcp_family(&text,AF_INET)&&text.data&&
		strstr(text.data,porthex)&&strstr(text.data,"1234"),
		"proc/net/tcp renders the same socket owner and port");
	free(text.data);text=(text_buffer){0};
	snprintf(porthex,sizeof(porthex),"%04X",(unsigned)udp6_port);
	check(!build_net_udp_family(&text,AF_INET6)&&text.data&&
		strstr(text.data,porthex),
		"proc/net/udp6 renders the same IPv6 socket port");
	free(text.data);text=(text_buffer){0};

	check(!object_property("/kernel/network/sockets","Entries",&summary)&&
		ipcbus_view_int(ipcbus_view_get(summary,"generation"),&generation),
		"read the socket generation for a bulk snapshot");
	r=network_socket_snapshot(0,generation,&reply_len);
	if(check(!r,"socket Snapshot returns a sealed Entries value")){
		int32_t fds[1]={-1};
		ipcbus_fdset fdset={.fds=fds,.count=1};
		int64_t schema=0,reply_instance=0,reply_generation=0,sample=0;
		reply_view=ipcbus_view_root(reply,reply_len,&fdset);
		check(ipcbus_view_int(ipcbus_view_get(reply_view,"schema_version"),
			&schema)&&schema==1&&
			ipcbus_view_int(ipcbus_view_get(reply_view,"instance"),
			&reply_instance)&&reply_instance==1&&
			ipcbus_view_int(ipcbus_view_get(reply_view,"generation"),
			&reply_generation)&&reply_generation==generation&&
			ipcbus_view_int(ipcbus_view_get(reply_view,"sample_ns"),
			&sample)&&sample>=0&&
			view_is_string(ipcbus_view_get(reply_view,"encoding"),
			"ipcbus-value")&&
			ipcbus_view_shm(ipcbus_view_get(reply_view,"value"),&shm)&&
			!shm.writable&&shm.size>0,
			"socket Snapshot carries identity, generation and SHM");
	}
	check(!network_socket_snapshot(1234,generation,&reply_len),
		"socket Snapshot serves an owner-scoped view");
	check(network_socket_snapshot(0,generation+1,&reply_len)==EAGAIN,
		"socket Snapshot rejects a stale generation");
	{
		ipcbus_writer w;
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"property");ipcbus_write_string(&w,"Info");
		ipcbus_write_map_end(&w);
		check(network_object_method(0,"/kernel/network/sockets",
			"Snapshot",&w,&reply_len)==EOPNOTSUPP,
			"socket Snapshot refuses a non-bulk property");
	}

	if(tcp_file)file_unref(tcp_file);
	if(udp6_file)file_unref(udp6_file);
	if(udp4_file)file_unref(udp4_file);
	tcp_file=udp6_file=udp4_file=NULL;
	check(!object_property("/kernel/network/sockets","Entries",&summary)&&
		ipcbus_view_int(ipcbus_view_get(summary,"count"),&count_after)&&
		count_after==count_before,
		"socket close restores the initial entry count");
	free(text.data);
	if(tcp_file)file_unref(tcp_file);
	if(udp6_file)file_unref(udp6_file);
	if(udp4_file)file_unref(udp4_file);
	if(sub)ipcbus_ksub_destroy(sub);
	if(conn)ipcbus_kconn_destroy(conn);
}

static int ipcbus_network_sockets_selftest(void){
	passed=failed=0;
	network_socket_object_tests();
	log_info("IPCBUS network socket self test done: %u passed, %u failed",
		passed,failed);
	return failed?-1:0;
}

REGISTER_DRIVER_SELFTEST(ipcbus_network_sockets,"ipcbus-network-sockets",
	"IPCBUS network socket objects",ipcbus_network_sockets_selftest,
	SELFTEST_DEFAULT);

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
	r=ipcbus_kconn_call(conn,path,"Request",data,len,reply,sizeof(reply),
		&reply_len,&status,1000);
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
	int status=0,r=ipcbus_kconn_call(conn,path,name,request,request_len,
		reply,sizeof(reply),&reply_len,&status,1000);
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
	for(unsigned i=0;i<100;i++){
		if(ipcbus_kproperty_get(path,"OwnerBus",buf,sizeof(buf),&len,NULL)==ENOENT)
			return true;
		task_msleep(10);
	}
	return false;
}

static int gpio_object_wait_release(gpio_chip*chip,unsigned offset){
	gpio_desc*desc;
	int r=EBUSY;
	for(unsigned i=0;i<100;i++){
		if(!(desc=gpio_to_desc(chip,offset,GPIO_ACTIVE_HIGH)))return errno?:ENODEV;
		r=gpiod_request(desc,"gpio-release-test");
		gpiod_put(desc);
		if(!r)return 0;
		task_msleep(10);
	}
	return r;
}

static int gpio_object_recv_event(ipcbus_kconn*conn,int64_t*offset,
	char*edge,size_t edge_size,int64_t*sequence){
	struct ipcbus_recv_ent ent;
	size_t got;
	for(unsigned i=0;i<100;i++){
		int r=ipcbus_kconn_recv(conn,NULL,0,&ent,1,10,&got);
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

static void gpio_object_tests(void){
	struct gpio_object_fixture fixture;
	gpio_chip chip;
	device*dev;
	ipcbus_kconn*conn=NULL,*other=NULL;
	ipcbus_ksub*sub=NULL;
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
	{
		uint32_t offsets[]={1};
		check(!gpio_object_request(conn,path,instance,offsets,1,"in",NULL,
			false,"rising",0,"bus-input",session,sizeof(session),
			&session_instance),
			"a failed group leaves the other lines free for a new group");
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
		perm_cred mine={.uid=0,.bus=((ipcbus_conn*)conn)->id};
		perm_cred theirs={.uid=0,.bus=((ipcbus_conn*)other)->id};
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
		if(msgs[i].flags&I2C_M_RD){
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
		I2C_FUNC_SMBUS_BYTE_DATA|I2C_FUNC_SMBUS_WORD_DATA;
}

static const i2c_algorithm i2c_object_algo={
	.master_xfer=i2c_object_xfer,
	.functionality=i2c_object_functionality,
};

static int i2c_object_call(const char*path,const char*name,
	const void*request,size_t request_len,size_t*out_len){
	int32_t status=0;
	int r=ipcbus_kconn_call(NULL,path,name,request,request_len,reply,
		sizeof(reply),out_len,&status,1000);
	return r?:status<0?-status:0;
}

static void i2c_object_tests(void){
	const char*path="/kernel/i2c/i2c-object-test";
	ipcbus_view info,view,value;
	ipcbus_writer w;
	const void*data;
	size_t len;
	int64_t number;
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
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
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
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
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

static const char*const loop_object_root="/kernel/block/loop";

static int loop_object_call(const char*path,const char*name,
	const void*request,size_t request_len,file*const*files,size_t nfiles,
	size_t*out_len){
	int32_t status=0;
	int r=ipcbus_kconn_call_files(NULL,path,name,request,request_len,files,
		nfiles,reply,sizeof(reply),out_len,&status,2000);
	if(out_len)reply_len=*out_len;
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

static void ipcbus_loop_object_tests(void){
	static uint8_t pattern[8192];
	uint8_t readback[512];
	file*backing=NULL,*readonly=NULL,*opened=NULL;
	file*files[1];
	ipcbus_writer w;
	ipcbus_view root,value,info;
	const void*data;
	const char*created;
	char path[64],other[64],third[64],fourth[64],dev[32];
	int64_t count0,count,number,instance,instance_other,instance_third;
	bool flag;
	size_t len;
	int r;

	for(size_t i=0;i<sizeof(pattern);i++)pattern[i]=(uint8_t)(i*7u+3u);
	r=shmem_file_create("loop-object-backing",sizeof(pattern),
		FILE_READ|FILE_WRITE,&backing);
	check(!r,"create a RAM-backed loop backing file");
	if(r)return;
	r=shmem_file_create("loop-object-readonly",512,FILE_READ,&readonly);
	check(!r,"create a read-only loop backing file");
	if(r)goto out;
	check(!file_pwrite(backing,0,pattern,sizeof(pattern)),
		"fill the loop backing file");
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

		r=loop_object_request(&w,instance_third,LOOP_REQ_LIMIT,0,2048,0,
			false,false,false);
		if(!r)r=loop_object_finish(&w,&data,&len);
		if(!r)r=loop_object_call(third,"Resize",data,len,NULL,0,&len);
		check(!r,"Resize updates the loop size limit");
		check(!loop_object_get(third,"Backing",&value)&&
			ipcbus_view_int(ipcbus_view_get(value,"size_limit_bytes"),
			&number)&&number==2048,
			"loop Backing follows Resize");
		r=loop_object_request(&w,instance_third,LOOP_REQ_LIMIT,0,513,0,
			false,false,false);
		if(!r)r=loop_object_finish(&w,&data,&len);
		if(!r)r=loop_object_call(third,"Resize",data,len,NULL,0,&len);
		check(r==EINVAL,"Resize rejects an unaligned limit");

		r=loop_object_request(&w,instance_third,LOOP_REQ_AC|LOOP_REQ_DIO,
			0,0,0,false,true,false);
		if(!r)r=loop_object_finish(&w,&data,&len);
		if(!r)r=loop_object_call(third,"SetFlags",data,len,NULL,0,&len);
		check(!r,"SetFlags updates loop flags");
		check(!loop_object_get(third,"Backing",&value)&&
			ipcbus_view_bool(ipcbus_view_get(value,"autoclear"),&flag)&&
			flag,"loop Backing follows SetFlags");
		r=loop_object_request(&w,instance_third,LOOP_REQ_AC|LOOP_REQ_DIO,
			0,0,0,false,true,true);
		if(!r)r=loop_object_finish(&w,&data,&len);
		if(!r)r=loop_object_call(third,"SetFlags",data,len,NULL,0,&len);
		check(r==EOPNOTSUPP,"SetFlags rejects unsupported direct I/O");
	}

	r=loop_object_request(&w,0,LOOP_REQ_BACKING|LOOP_REQ_OFFSET,
		1,0,0,true,false,false);
	if(!r)r=loop_object_finish(&w,&data,&len);
	files[0]=backing;
	if(!r)r=loop_object_call(loop_object_root,"Create",data,len,files,1,
		&len);
	check(r==EINVAL,"loop Create rejects an unaligned offset");

	r=loop_object_request(&w,0,LOOP_REQ_BACKING|LOOP_REQ_OFFSET,
		16384,0,0,true,false,false);
	if(!r)r=loop_object_finish(&w,&data,&len);
	files[0]=backing;
	if(!r)r=loop_object_call(loop_object_root,"Create",data,len,files,1,
		&len);
	check(r==ERANGE,"loop Create rejects an offset beyond the file");

	r=loop_object_request(&w,0,LOOP_REQ_BACKING|LOOP_REQ_DIO,
		0,0,0,true,false,true);
	if(!r)r=loop_object_finish(&w,&data,&len);
	files[0]=backing;
	if(!r)r=loop_object_call(loop_object_root,"Create",data,len,files,1,
		&len);
	check(r==EOPNOTSUPP,"loop Create rejects unsupported direct I/O");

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
	files[0]=opened;
	if(!r)r=loop_object_call(loop_object_root,"Create",data,len,files,1,
		&len);
	check(r==ELOOP,"loop Create refuses loop-on-loop recursion");
	if(opened){
		file_close(opened);
		opened=NULL;
	}

	if(third[0]){
		check(!loop_object_detach(third,instance_third),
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
		for(unsigned i=0;i<200&&loop_object_configured(fourth);i++)
			task_msleep(10);
		check(!loop_object_configured(fourth),
			"the last close detaches an autoclear loop");
	}

	if(path[0]&&instance>0&&loop_object_configured(path))
		(void)loop_object_detach(path,instance);
	if(other[0]&&instance_other>0&&loop_object_configured(other))
		(void)loop_object_detach(other,instance_other);
	check(!loop_object_get(loop_object_root,"Count",&value)&&
		ipcbus_view_int(value,&count)&&count==count0,
		"detaching every test loop restores the collection count");
out:
	if(readonly)file_unref(readonly);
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
	char session[256],ro_session[256];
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
	for(unsigned i=0;i<100&&((mtd&&mtd->users)||(read_only&&read_only->users));i++)
		task_msleep(10);
	if(mtd&&mtd->registered)(void)mtd_unregister(mtd);
	if(read_only&&read_only->registered)(void)mtd_unregister(read_only);
	if(mtd){free(mtd->priv);free(mtd);}
	if(read_only){free(read_only->priv);free(read_only);}
}

static int ipcbus_loop_objects_selftest(void){
	passed=failed=0;
	ipcbus_loop_object_tests();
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

static void ipcbus_usb_object_tests(void){
	usb_test_state state;
	usb_device*udev=NULL;
	char path[256]={0},session[256]={0},second[256]={0};
	ipcbus_view root,info,state_view,interfaces;
	const uint8_t*blob=NULL;
	size_t blob_length=0,data_length=0;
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
