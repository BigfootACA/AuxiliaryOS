/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../savedstate.h"
#include<conf.h>
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<string.h>
#include<unistd.h>

#define STATE_FILE "/tmp/confd-savedstate.bin"

static bool same_value(const ipcbus_value*a,const ipcbus_value*b){
	ipcbus_writer x,y;bool same;
	if(!a||!b||ipcbus_value_type(a)!=ipcbus_value_type(b)||ipcbus_value_count(a)!=ipcbus_value_count(b))return false;
	if(ipcbus_value_type(a)==IPCBUS_TYPE_MAP||ipcbus_value_type(a)==IPCBUS_TYPE_ARRAY){
		for(size_t i=0;i<ipcbus_value_count(a);i++){
			const char*key=ipcbus_value_type(a)==IPCBUS_TYPE_MAP?ipcbus_value_key_at(a,i):NULL;
			if(!same_value(key?ipcbus_value_get(a,key):ipcbus_value_at(a,i),key?ipcbus_value_get(b,key):ipcbus_value_at(b,i)))return false;
		}
		return true;
	}
	ipcbus_writer_init(&x,NULL,0);ipcbus_writer_init(&y,NULL,0);same=!ipcbus_value_write(a,&x)&&!ipcbus_value_write(b,&y)&&x.len==y.len&&!memcmp(x.buf,y.buf,x.len);ipcbus_writer_fini(&x);ipcbus_writer_fini(&y);return same;
}

void confd_test_savedstate(void(*check)(bool,const char*)){
	confd_saved_state_store store={0},loaded={0};confd_saved_state_key key={1,2,3,4};
	ipcbus_value*payload=ipcbus_value_map(),*copy=NULL;uint64_t revision=0;int64_t schema=0;uint64_t generation=0;
	unsigned passed=0,failed=0;
	#define TEST(ok,name) do{bool result=(ok);check(result,name);if(result)passed++;else failed++;}while(0)
	unlink(STATE_FILE);
	TEST(confd_saved_state_init(&store,STATE_FILE)==0,"state store starts with no checkpoint");
	if(payload){ipcbus_value_set(payload,"edit",ipcbus_value_string("draft"));ipcbus_value_set(payload,"selection",ipcbus_value_int(7));ipcbus_value_set(payload,"scroll",ipcbus_value_int(12));}
	{
		ipcbus_writer w;ipcbus_writer_init(&w,NULL,0);ipcbus_value_write(payload,&w);
		TEST(confd_saved_state_commit(&store,&key,1,1,0,1,ipcbus_view_root(w.buf,w.len,NULL),9,1000,123,&revision)<0&&errno==EACCES,"commit before an authenticated bind is rejected");ipcbus_writer_fini(&w);
	}
	TEST(confd_saved_state_bind(&store,&key,1,5,7,9,1000,123,&revision)==0&&revision==0,"bind installs a runtime writer without changing revision");
	TEST(confd_saved_state_arm(&store,&key,7,1,9,1000,123,&revision)==0,"save command is explicitly armed");
	{
		ipcbus_writer w;ipcbus_writer_init(&w,NULL,0);ipcbus_value_write(payload,&w);
		TEST(confd_saved_state_commit(&store,&key,7,1,0,1,ipcbus_view_root(w.buf,w.len,NULL),9,1000,123,&revision)==0&&revision==1,"typed payload commits at one durable revision");ipcbus_writer_fini(&w);
	}
	TEST(confd_saved_state_read(&store,&key,7,9,1000,123,&schema,&generation,&revision,&copy)==0&&schema==1&&generation==5&&revision==1&&same_value(payload,copy),"restore reads the complete checkpoint and metadata");ipcbus_value_free(copy);copy=NULL;
	TEST(confd_saved_state_arm(&store,&key,7,2,9,1000,123,NULL)==0&&confd_saved_state_commit(&store,&key,7,2,0,1,(ipcbus_view){0},9,1000,123,NULL)<0&&errno==EAGAIN&&confd_saved_state_cancel(&store,&key,7,2,9,1000,123,NULL)==0,"stale CAS and missing payload cannot replace a checkpoint");
	TEST(confd_saved_state_bind(&store,&key,1,5,7,10,1000,123,NULL)<0&&errno==ESTALE,"a copied bus cannot rebind an active runtime");
	{
		ipcbus_value*blob=ipcbus_value_map();ipcbus_value_set(blob,"fd",ipcbus_value_blob("x",1));
		ipcbus_writer w;ipcbus_writer_init(&w,NULL,0);ipcbus_value_write(blob,&w);confd_saved_state_arm(&store,&key,7,3,9,1000,123,NULL);
		TEST(confd_saved_state_commit(&store,&key,7,3,1,1,ipcbus_view_root(w.buf,w.len,NULL),9,1000,123,NULL)<0&&errno==EOPNOTSUPP,"opaque blob values are rejected");
		ipcbus_writer_fini(&w);ipcbus_value_free(blob);
	}
	confd_saved_state_fini(&store);
	TEST(confd_saved_state_init(&loaded,STATE_FILE)==0&&confd_saved_state_read(&loaded,&key,7,9,1000,123,&schema,&generation,&revision,&copy)==0&&revision==1&&same_value(payload,copy),"a restart selects the last complete durable revision");
	ipcbus_value_free(copy);copy=NULL;
	TEST(confd_saved_state_revoke(&loaded,&key,7,9,1000,123,&revision)==0&&confd_saved_state_read(&loaded,&key,7,9,1000,123,&schema,&generation,&revision,&copy)<0&&errno==EACCES,"revoking the writer fences late app calls");
	ipcbus_value_free(copy);copy=NULL;
	TEST(confd_saved_state_drop(&loaded,&key,7,10,1000,123)<0&&errno==EACCES,"a copied bus cannot drop retained state");
	TEST(confd_saved_state_bind(&loaded,&key,1,5,8,11,1000,123,NULL)==0&&confd_saved_state_drop(&loaded,&key,8,11,1000,123)==0&&confd_saved_state_read(&loaded,&key,8,11,1000,123,&schema,&generation,&revision,&copy)==0&&!copy,"close drops the retained checkpoint");
	ipcbus_value_free(copy);confd_saved_state_fini(&loaded);ipcbus_value_free(payload);unlink(STATE_FILE);
	printf("confd savedstate: %u checks, %u failures\n",passed+failed,failed);
	#undef TEST
}

static ipcbus_value*ipc_args(const ipcbus_value*payload,uint64_t command,
	uint64_t expected_revision){
	ipcbus_value*args=ipcbus_value_map();
	if(!args||ipcbus_value_set(args,"user",ipcbus_value_int(getuid()))<0||
		ipcbus_value_set(args,"app",ipcbus_value_int(77))<0||
		ipcbus_value_set(args,"task",ipcbus_value_int(9))<0||
		ipcbus_value_set(args,"activity",ipcbus_value_int(4))<0||
		ipcbus_value_set(args,"runtimeEpoch",ipcbus_value_int(11))<0||
		ipcbus_value_set(args,"schema",ipcbus_value_int(1))<0||
		ipcbus_value_set(args,"generation",ipcbus_value_int(1))<0||
		ipcbus_value_set(args,"command",ipcbus_value_int(command))<0||
		ipcbus_value_set(args,"expectedRevision",ipcbus_value_int(expected_revision))<0){
		ipcbus_value_free(args);return NULL;
	}
	if(payload){
		ipcbus_writer writer;ipcbus_value*copy=NULL;ipcbus_writer_init(&writer,NULL,0);
		if(ipcbus_value_write(payload,&writer)<0||
			!(copy=ipcbus_value_from_view(ipcbus_view_root(writer.buf,writer.len,NULL)))||
			ipcbus_value_set(args,"payload",copy)<0){
			ipcbus_value_free(copy);ipcbus_writer_fini(&writer);ipcbus_value_free(args);return NULL;
		}
		ipcbus_writer_fini(&writer);
	}
	return args;
}

static int ipc_state_call(int bus,const char*method,ipcbus_value*args,
	ipcbus_result*result){
	int r=ipcbus_call_method(bus,CONF_SAVED_STATE_PATH,method,args,result);
	ipcbus_value_free(args);return r;
}

void confd_test_savedstate_ipc(int bus,void(*check)(bool,const char*)){
	ipcbus_value*payload=ipcbus_value_map(),*result_payload=NULL;ipcbus_result result={0};
	int r;int64_t revision;
	if(payload)ipcbus_value_set(payload,"edit",ipcbus_value_string("ipc"));
	r=ipc_state_call(bus,"BindActivity",ipc_args(NULL,0,0),&result);
	check(r==0&&result.status==0,"saved-state BindActivity is published on IPCBUS");
	ipcbus_result_release(bus,&result);
	r=ipc_state_call(bus,"ArmSave",ipc_args(NULL,1,0),&result);
	check(r==0&&result.status==0,"saved-state ArmSave is published on IPCBUS");
	ipcbus_result_release(bus,&result);
	r=ipc_state_call(bus,"CommitSave",ipc_args(payload,1,0),&result);
	check(r==0&&result.status==0&&ipcbus_view_int(ipcbus_view_get(result.value,"revision"),&revision)&&revision==1,
		"saved-state CommitSave returns a durable revision over IPCBUS");
	ipcbus_result_release(bus,&result);
	r=ipc_state_call(bus,"ReadState",ipc_args(NULL,0,0),&result);
	if(!r&&result.status==0){
		ipcbus_view value=ipcbus_view_get(result.value,"payload");
		result_payload=ipcbus_value_from_view(value);
	}
	check(r==0&&result.status==0&&result_payload&&same_value(payload,result_payload),
		"saved-state ReadState returns the committed map over IPCBUS");
	ipcbus_value_free(result_payload);result_payload=NULL;ipcbus_result_release(bus,&result);
	r=ipc_state_call(bus,"ArmSave",ipc_args(NULL,2,0),&result);ipcbus_result_release(bus,&result);
	r=ipc_state_call(bus,"CommitSave",ipc_args(payload,2,0),&result);
	check(r==0&&result.status==-EAGAIN,"saved-state stale CAS is rejected over IPCBUS");
	ipcbus_result_release(bus,&result);
	{
		ipcbus_value*bad=ipcbus_value_int(1);
		r=ipc_state_call(bus,"CancelSave",ipc_args(NULL,2,1),&result);ipcbus_result_release(bus,&result);
		r=ipc_state_call(bus,"ArmSave",ipc_args(NULL,3,1),&result);ipcbus_result_release(bus,&result);
		r=ipc_state_call(bus,"CommitSave",ipc_args(bad,3,1),&result);
		check(r==0&&result.status==-EINVAL,"saved-state non-map payload is rejected over IPCBUS");
		ipcbus_result_release(bus,&result);
	}
	ipcbus_value_free(payload);
}
