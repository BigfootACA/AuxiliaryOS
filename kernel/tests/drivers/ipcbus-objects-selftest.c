/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "ipcbus-objects-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/tests/selftest.h>
#include"../../ipc/ipcbus/ipcbus-private.h"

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
		r=ipcbus_kmethod_invoke(m,&kc,&status);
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
