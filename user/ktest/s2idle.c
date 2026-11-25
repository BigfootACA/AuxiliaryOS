// SPDX-License-Identifier: LGPL-3.0-or-later

#include<errno.h>
#include<ipcbus.h>
#include<stdio.h>
#include<sys/capability.h>
#include<time.h>
#include<unistd.h>

#define PATH "/kernel/power/suspend"

extern void ktest_check(bool ok,const char*what);

static int call(int bus,const char*member,ipcbus_value*value,int64_t*id){
	ipcbus_result reply={0};
	int r=ipcbus_call_method(bus,PATH,member,value,&reply);
	ipcbus_value_free(value);
	if(r<0)return -errno;
	r=reply.status;
	if(!r&&id&&!ipcbus_view_int(ipcbus_view_get(reply.value,"id"),id))r=-EINVAL;
	ipcbus_result_release(bus,&reply);
	return r;
}

static ipcbus_value*lease(int64_t ms){
	ipcbus_value*v=ipcbus_value_map();
	ipcbus_value_set(v,"tag",ipcbus_value_string("test-lease"));
	ipcbus_value_set(v,"timeout_ms",ipcbus_value_int(ms));
	return v;
}

static int release(int bus,int64_t id){
	ipcbus_value*v=ipcbus_value_map();
	ipcbus_value_set(v,"id",ipcbus_value_int(id));
	return call(bus,"Release",v,NULL);
}

static int bad_reply(int bus,uint64_t reply,uint32_t cap){
	ipcbus_writer w;
	uint64_t buf[32];
	const void*data;
	size_t len;
	ipcbus_writer_init(&w,buf,sizeof(buf));
	ipcbus_value*v=lease(10000);
	ipcbus_value_write(v,&w);
	ipcbus_value_free(v);
	int r=ipcbus_writer_finish(&w,&data,&len);
	if(!r){
		struct ipcbus_call_args a={
			.path=(uintptr_t)PATH,.name=(uintptr_t)"Acquire",
			.data=(uintptr_t)data,.len=len,.reply=reply,.reply_cap=cap,.timeout_ms=1000,
		};
		r=ipcbus_sys_call(bus,&a)<0?-errno:a.status;
	}
	ipcbus_writer_fini(&w);
	return r;
}

static int policy(int bus,bool enable){
	return call(bus,enable?"StartAutosleep":"StopAutosleep",ipcbus_value_null(),NULL);
}

static bool status(int bus,int64_t*active,bool*supported,bool*enabled){
	ipcbus_result r={0};
	if(ipcbus_read_property(bus,PATH,"Status",&r)<0)return false;
	bool ok=ipcbus_view_int(ipcbus_view_get(r.value,"active"),active)&&
		ipcbus_view_bool(ipcbus_view_get(r.value,"supported"),supported)&&
		ipcbus_view_bool(ipcbus_view_get(r.value,"autosleep"),enabled);
	ipcbus_result_release(bus,&r);
	return ok;
}

static bool without_caps(int bus,int64_t id){
	struct __user_cap_header_struct head={.version=_LINUX_CAPABILITY_VERSION_3};
	struct __user_cap_data_struct saved[2]={0},caps[2];
	if(capget(&head,saved))return false;
	caps[0]=saved[0];
	caps[1]=saved[1];
	caps[0].effective&=~(1U<<CAP_SYS_ADMIN);
	caps[1].effective&=~(1U<<(CAP_BLOCK_SUSPEND-32));
	if(capset(&head,caps))return false;
	int acquire_rc=call(bus,"Acquire",lease(1000),NULL);
	int start_rc=policy(bus,true);
	int release_rc=release(bus,id);
	bool ok=!capset(&head,saved)&&acquire_rc==-EPERM&&start_rc==-EPERM&&!release_rc;
	if(!ok)fprintf(stderr,"s2idle: dropped caps acquire=%d start=%d release=%d\n",acquire_rc,start_rc,release_rc);
	return ok;
}

static void test_bus(bool expected_support){
	int bus=ipcbus_create(),peer=ipcbus_create(),hold=-1;
	int64_t active=-1,first=0,last=0,short_id=0,id=0;
	bool supported=false,enabled=false;
	if(bus<0||peer<0){ktest_check(false,"open independent suspend bus instances");goto out;}
	ktest_check(status(bus,&active,&supported,&enabled)&&active==0&&!enabled,"live status reports policy off");
	ktest_check(supported==expected_support,"only the qualified backend advertises support");
	ktest_check(call(bus,"Acquire",lease(-1),NULL)==-ERANGE,"negative wake lease duration is rejected");
	ktest_check(bad_reply(bus,0,0)==-EMSGSIZE&&bad_reply(bus,1,128)==-EFAULT,
		"short and invalid reply buffers fail before a lease is active");
	ipcbus_value*oneway=lease(10000);
	(void)ipcbus_call_method_oneway(bus,PATH,"Acquire",oneway);
	ipcbus_value_free(oneway);
	ktest_check(status(bus,&active,&supported,&enabled)&&active==0,"failed and one-way calls leave no active lease");
	ktest_check(!call(bus,"Acquire",lease(10000),&first)&&first>0&&
		!call(bus,"Acquire",lease(10000),&last)&&last!=first,"two same-tag leases have independent IDs");
	ktest_check(status(peer,&active,&supported,&enabled)&&active==2,"status counts both live leases");
	ktest_check(release(peer,first)==-ENOENT,"another bus with the same UID cannot release a lease");
	ktest_check(!release(bus,first)&&release(bus,first)==-ENOENT,"release is single use");

	ktest_check(without_caps(bus,last),
		"root needs effective capabilities to acquire and start, but may still release");
	(void)release(bus,last);

	ktest_check(!call(bus,"Acquire",lease(120),&short_id),"reserve a short lease");
	struct timespec delay={.tv_nsec=200000000};
	(void)nanosleep(&delay,NULL);
	ktest_check(release(bus,short_id)==-ENOENT&&status(peer,&active,&supported,&enabled)&&active==0,
		"an expired lease cannot be released and stops blocking autosleep");

	for(unsigned i=0;i<8;i++)
		ktest_check(!call(bus,"Acquire",lease(10000),&id),"acquire within the connection quota");
	ktest_check(call(bus,"Acquire",lease(10000),NULL)==-EDQUOT,"the ninth lease exceeds the connection quota");
	hold=dup(bus);
	ktest_check(hold>=0,"duplicate the connection");
	close(bus);
	bus=-1;
	ktest_check(status(peer,&active,&supported,&enabled)&&active==8,"an open duplicate retains its leases");
	if(hold>=0){close(hold);hold=-1;}
	ktest_check(status(peer,&active,&supported,&enabled)&&active==0,"the final close releases all leases");

	if(supported){
		hold=ipcbus_create();
		ktest_check(hold>=0&&!policy(hold,true)&&!policy(hold,true)&&policy(peer,true)==-EBUSY,
			"start is idempotent for its control bus and rejects a second owner");
		ktest_check(status(peer,&active,&supported,&enabled)&&enabled,"enabled policy appears in live status");
		if(hold>=0){close(hold);hold=-1;}
		ktest_check(status(peer,&active,&supported,&enabled)&&!enabled,"the control bus final close disables autosleep");
		ktest_check(!policy(peer,true)&&!policy(peer,false)&&!policy(peer,false),"a new owner can start and stop idempotently");
	}else ktest_check(policy(peer,true)==-EOPNOTSUPP,"an unqualified backend cannot start autosleep");
out:
	if(bus>=0)close(bus);
	if(peer>=0)close(peer);
	if(hold>=0)close(hold);
}

void test_s2idle(void){
	test_bus(true);
}

void test_s2idle_unsupported(void){
	test_bus(false);
}
