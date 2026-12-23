/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define _GNU_SOURCE

#include"../savedstate.h"
#include<conf.h>
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<string.h>
#include<sys/wait.h>
#include<unistd.h>

extern int setenv(const char*,const char*,int);
extern int unsetenv(const char*);

#define STATE_FILE "/tmp/confd-savedstate.bin"
#define DURABLE_FILE "/tmp/confd-savedstate-durable.bin"
#define DURABLE_BACKUP DURABLE_FILE ".bak"
#define QUOTA_FILE "/tmp/confd-savedstate-quota.bin"
#define TEST_PACKAGE_UID 100000U

static uint64_t test_app_id(const char*name){
	uint64_t hash=UINT64_C(1469598103934665603);
	if(!name)return 0;
	for(const unsigned char*p=(const unsigned char*)name;*p;p++)hash=(hash^*p)*UINT64_C(1099511628211);
	return hash&INT64_MAX;
}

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

static bool state_writer_kept(pid_t tgid){(void)tgid;return false;}
static bool state_writer_left(pid_t tgid){return tgid!=518;}

/* The first save of an activity, by a writer of its own. */
static int state_store(confd_saved_state_store*store,uint64_t user,uint64_t app,uint64_t task,uint64_t activity){
	confd_saved_state_key key={user,app,task,activity};
	const uint64_t bus=1000+user*64+activity;const pid_t pid=(pid_t)(2000+activity);
	ipcbus_value*value=ipcbus_value_map();ipcbus_writer w;int r=-1,saved;
	ipcbus_writer_init(&w,NULL,0);
	if(value&&!ipcbus_value_set(value,"value",ipcbus_value_int(1))&&!ipcbus_value_write(value,&w)&&
		!confd_saved_state_bind(store,&key,1,1,1,bus,(uid_t)user,pid,NULL)&&
		!confd_saved_state_arm(store,&key,1,1,bus,(uid_t)user,pid,NULL))
		r=confd_saved_state_commit(store,&key,1,1,0,1,ipcbus_view_root(w.buf,w.len,NULL),bus,(uid_t)user,pid,NULL);
	saved=errno;ipcbus_writer_fini(&w);ipcbus_value_free(value);errno=saved;return r;
}

/* A file from before the shares: one package holds count activities, every other one empty. */
static bool state_write_old(const char*path,unsigned count){
	static const char*const zero[]={"generation","runtimeEpoch","revision","writerBus","writerUid","writerTgid","saveCommand"};
	ipcbus_value*root=ipcbus_value_map(),*records=ipcbus_value_array();ipcbus_writer w;
	bool ok=root&&records;int fd=-1;
	for(unsigned i=0;ok&&i<count;i++){
		ipcbus_value*record=ipcbus_value_map(),*payload=i&1U?ipcbus_value_null():ipcbus_value_map();
		ok=record&&payload&&!ipcbus_value_set(record,"user",ipcbus_value_int(TEST_PACKAGE_UID))&&
			!ipcbus_value_set(record,"app",ipcbus_value_int(1))&&!ipcbus_value_set(record,"task",ipcbus_value_int(1))&&
			!ipcbus_value_set(record,"activity",ipcbus_value_int(1+i))&&!ipcbus_value_set(record,"schema",ipcbus_value_int(1))&&
			!ipcbus_value_set(record,"armed",ipcbus_value_bool(false));
		for(size_t j=0;ok&&j<sizeof(zero)/sizeof(*zero);j++)ok=!ipcbus_value_set(record,zero[j],ipcbus_value_int(0));
		ok=ok&&!ipcbus_value_set(record,"payload",payload)&&!ipcbus_value_append(records,record);
	}
	ok=ok&&!ipcbus_value_set(root,"version",ipcbus_value_int(1))&&!ipcbus_value_set(root,"records",records);
	ipcbus_writer_init(&w,NULL,0);
	ok=ok&&!ipcbus_value_write(root,&w)&&(fd=open(path,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0600))>=0&&
		write(fd,w.buf,w.len)==(ssize_t)w.len;
	if(fd>=0)close(fd);
	ipcbus_writer_fini(&w);ipcbus_value_free(root);return ok;
}

void confd_test_savedstate(void(*check)(bool,const char*)){
	confd_saved_state_store store={0},loaded={0};confd_saved_state_key key={1,2,3,4};
	ipcbus_value*payload=ipcbus_value_map(),*copy=NULL;uint64_t revision=0;int64_t schema=0;uint64_t generation=0;
	unsigned passed=0,failed=0;
	#define TEST(ok,name) do{bool result=(ok);check(result,name);if(result)passed++;else failed++;}while(0)
	unlink(STATE_FILE);unlink(STATE_FILE ".pending");unlink(DURABLE_FILE ".pending");unlink(QUOTA_FILE ".pending");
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
	TEST(confd_saved_state_bind(&loaded,&key,1,5,8,11,1000,123,NULL)==0&&
		confd_saved_state_drop(&loaded,&key,8,11,1000,123)==0&&
		confd_saved_state_read(&loaded,&key,8,11,1000,123,&schema,&generation,&revision,&copy)==0&&!copy,
		"close drops the retained checkpoint");
	ipcbus_value_free(copy);confd_saved_state_fini(&loaded);ipcbus_value_free(payload);unlink(STATE_FILE);
	{
		confd_saved_state_store durable={0},recovered={0};
		confd_saved_state_key durable_key={1000,9001,1,1};
		ipcbus_value *first=ipcbus_value_map(),*second=ipcbus_value_map();
		ipcbus_value *durable_copy=NULL;uint64_t durable_revision=0;
		if(first)ipcbus_value_set(first,"value",ipcbus_value_string("first"));
		if(second)ipcbus_value_set(second,"value",ipcbus_value_string("second"));
		unlink(DURABLE_FILE);unlink(DURABLE_BACKUP);
		TEST(confd_saved_state_init(&durable,DURABLE_FILE)==0&&
			confd_saved_state_bind(&durable,&durable_key,1,1,1,1,1000,123,NULL)==0&&
			confd_saved_state_arm(&durable,&durable_key,1,1,1,1000,123,NULL)==0,
			"durability setup accepts a registered writer");
		{
			ipcbus_writer w;ipcbus_writer_init(&w,NULL,0);ipcbus_value_write(first,&w);
			TEST(confd_saved_state_commit(&durable,&durable_key,1,1,0,1,
				ipcbus_view_root(w.buf,w.len,NULL),1,1000,123,&durable_revision)==0&&durable_revision==1,
				"durability keeps the first complete generation");
			ipcbus_writer_fini(&w);
		}
		{
			ipcbus_writer w;ipcbus_writer_init(&w,NULL,0);
			ipcbus_value_write(second,&w);
			TEST(confd_saved_state_arm(&durable,&durable_key,1,2,1,1000,123,NULL)==0&&
				confd_saved_state_commit(&durable,&durable_key,1,2,1,1,
					ipcbus_view_root(w.buf,w.len,NULL),1,1000,123,&durable_revision)==0&&durable_revision==2,
				"durability rotates a complete backup before replacement");
			ipcbus_writer_fini(&w);
		}
		confd_saved_state_fini(&durable);
		{
			int fd=open(DURABLE_FILE,O_WRONLY|O_TRUNC|O_CLOEXEC);
			if(fd>=0){(void)write(fd,"{broken",7);close(fd);}
		}
		TEST(confd_saved_state_init(&recovered,DURABLE_FILE)==0&&
			confd_saved_state_read(&recovered,&durable_key,1,1,1000,123,&schema,&generation,&durable_revision,&durable_copy)==0&&
			durable_revision==1&&same_value(first,durable_copy),
			"restart recovers the previous complete generation after corruption");
		ipcbus_value_free(durable_copy);confd_saved_state_fini(&recovered);
		ipcbus_value_free(first);ipcbus_value_free(second);
		unlink(DURABLE_FILE);unlink(DURABLE_BACKUP);
	}
	{
		confd_saved_state_store missing={0},missing_recovered={0};
		confd_saved_state_key missing_key={1000,9003,1,1};
		ipcbus_value *value=ipcbus_value_map(),*latest=ipcbus_value_map(),*missing_copy=NULL;
		uint64_t missing_revision=0;
		if(value)ipcbus_value_set(value,"value",ipcbus_value_string("backup"));
		if(latest)ipcbus_value_set(latest,"value",ipcbus_value_string("latest"));
		unlink(DURABLE_FILE);unlink(DURABLE_BACKUP);
		TEST(confd_saved_state_init(&missing,DURABLE_FILE)==0&&
			confd_saved_state_bind(&missing,&missing_key,1,1,3,3,1000,125,NULL)==0&&
			confd_saved_state_arm(&missing,&missing_key,3,1,3,1000,125,NULL)==0,
			"missing-current setup accepts a complete writer");
		{
			ipcbus_writer w;ipcbus_writer_init(&w,NULL,0);ipcbus_value_write(value,&w);
			TEST(confd_saved_state_commit(&missing,&missing_key,3,1,0,1,
				ipcbus_view_root(w.buf,w.len,NULL),3,1000,125,&missing_revision)==0,
				"missing-current setup commits the first generation");
			ipcbus_writer_fini(&w);
		}
		{
			ipcbus_writer w;ipcbus_writer_init(&w,NULL,0);ipcbus_value_write(latest,&w);
			TEST(confd_saved_state_arm(&missing,&missing_key,3,2,3,1000,125,NULL)==0&&
				confd_saved_state_commit(&missing,&missing_key,3,2,1,1,
					ipcbus_view_root(w.buf,w.len,NULL),3,1000,125,&missing_revision)==0&&
				missing_revision==2,"missing-current setup rotates a complete backup");
			ipcbus_writer_fini(&w);
		}
		confd_saved_state_fini(&missing);unlink(DURABLE_FILE);
		TEST(confd_saved_state_init(&missing_recovered,DURABLE_FILE)==0&&
			confd_saved_state_read(&missing_recovered,&missing_key,3,3,1000,125,
				&schema,&generation,&missing_revision,&missing_copy)==0&&
			missing_revision==1&&same_value(value,missing_copy),
			"restart restores a complete backup when current is missing");
		ipcbus_value_free(missing_copy);confd_saved_state_fini(&missing_recovered);
		ipcbus_value_free(value);ipcbus_value_free(latest);unlink(DURABLE_FILE);unlink(DURABLE_BACKUP);
	}
	{
		confd_saved_state_store broken={0};int fd;bool preserved;
		unlink(STATE_FILE);unlink(STATE_FILE ".bak");
		fd=open(STATE_FILE,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0600);
		if(fd>=0){(void)write(fd,"{broken",7);close(fd);}
		errno=0;
		TEST(confd_saved_state_init(&broken,STATE_FILE)<0&&errno==EINVAL&&access(STATE_FILE,F_OK)==0,
			"a malformed current without backup fails closed and is preserved");
		preserved=access(STATE_FILE,F_OK)==0;
		confd_saved_state_fini(&broken);unlink(STATE_FILE);unlink(STATE_FILE ".bak");
		(void)preserved;
	}
	{
		confd_saved_state_store fault={0},fault_recovered={0};
		confd_saved_state_key fault_key={1000,9002,1,1};
		ipcbus_value*value=ipcbus_value_map(),*fault_copy=NULL;uint64_t fault_revision=0;
		if(value)ipcbus_value_set(value,"value",ipcbus_value_string("stable"));
		unlink(DURABLE_FILE);unlink(DURABLE_BACKUP);
		TEST(confd_saved_state_init(&fault,DURABLE_FILE)==0&&
			confd_saved_state_bind(&fault,&fault_key,1,1,2,2,1000,124,NULL)==0&&
			confd_saved_state_arm(&fault,&fault_key,2,1,2,1000,124,NULL)==0,
			"directory-sync fault setup succeeds");
		{
			ipcbus_writer w;ipcbus_writer_init(&w,NULL,0);ipcbus_value_write(value,&w);
			setenv("CONFD_SAVED_STATE_FAIL_DIRSYNC","final",1);
			TEST(confd_saved_state_commit(&fault,&fault_key,2,1,0,1,
				ipcbus_view_root(w.buf,w.len,NULL),2,1000,124,&fault_revision)<0&&errno==EIO,
				"directory-sync failure does not acknowledge a save");
			unsetenv("CONFD_SAVED_STATE_FAIL_DIRSYNC");ipcbus_writer_fini(&w);
		}
		confd_saved_state_fini(&fault);
		TEST(confd_saved_state_init(&fault_recovered,DURABLE_FILE)==0&&
			confd_saved_state_read(&fault_recovered,&fault_key,2,2,1000,124,&schema,&generation,&fault_revision,&fault_copy)==0&&
			fault_revision==0&&!fault_copy,
			"directory-sync failure leaves the old complete record visible");
		ipcbus_value_free(fault_copy);confd_saved_state_fini(&fault_recovered);ipcbus_value_free(value);
		unlink(DURABLE_FILE);unlink(DURABLE_BACKUP);
	}
	{
		confd_saved_state_store quota={0};
		bool all;
		unlink(QUOTA_FILE);unlink(QUOTA_FILE ".bak");
		all=confd_saved_state_init(&quota,QUOTA_FILE)==0;
		for(unsigned i=0;all&&i<CONFD_SAVED_STATE_MAX_APP_RECORDS;i++)all=state_store(&quota,TEST_PACKAGE_UID,1,1,1+i)==0;
		errno=0;
		TEST(all&&state_store(&quota,TEST_PACKAGE_UID,1,1,99)<0&&errno==E2BIG,"a package that fills its share saves no more");
		for(unsigned i=CONFD_SAVED_STATE_MAX_APP_RECORDS;all&&i<CONFD_SAVED_STATE_MAX_PACKAGE_RECORDS;i++)
			all=state_store(&quota,TEST_PACKAGE_UID+i/CONFD_SAVED_STATE_MAX_APP_RECORDS,1,1,1+i)==0;
		errno=0;
		TEST(all&&state_store(&quota,TEST_PACKAGE_UID+900,1,1,1)<0&&errno==E2BIG,"the packages together have a share too");
		for(unsigned i=CONFD_SAVED_STATE_MAX_PACKAGE_RECORDS;all&&i<CONFD_SAVED_STATE_MAX_RECORDS;i++)
			all=state_store(&quota,1000,10000+i,1,1+i)==0;
		TEST(all,"the system's users save when the packages have used theirs up");
		errno=0;
		TEST(all&&state_store(&quota,1001,1,1,1)<0&&errno==E2BIG,"aggregate record quota rejects the next app checkpoint");
		confd_saved_state_fini(&quota);
		TEST(all&&confd_saved_state_init(&quota,QUOTA_FILE)==0,"a full store loads again");
		confd_saved_state_fini(&quota);unlink(QUOTA_FILE);unlink(QUOTA_FILE ".bak");
	}
	{
		confd_saved_state_store limits={0};
		bool all;
		unlink(QUOTA_FILE);unlink(QUOTA_FILE ".bak");
		all=confd_saved_state_init(&limits,QUOTA_FILE)==0;
		for(unsigned i=0;all&&i<CONFD_SAVED_STATE_MAX_SESSION_TASKS;i++)all=state_store(&limits,1000,9100+i,1+i,1)==0;
		errno=0;
		TEST(all&&state_store(&limits,1000,9200,99,1)<0&&errno==E2BIG&&state_store(&limits,1000,9200,1,1)==0,
			"the session quota rejects another task but not another application of one");
		confd_saved_state_fini(&limits);unlink(QUOTA_FILE);unlink(QUOTA_FILE ".bak");
	}
	{
		confd_saved_state_store bound={0};
		confd_saved_state_key bound_key={TEST_PACKAGE_UID,1,1,1},left={0};
		unsigned reclaimed=0;bool all;
		unlink(QUOTA_FILE);unlink(QUOTA_FILE ".bak");
		all=confd_saved_state_init(&bound,QUOTA_FILE)==0;
		for(unsigned i=0;all&&i<CONFD_SAVED_STATE_MAX_APP_BOUND;i++){
			bound_key.activity=1+i;
			all=confd_saved_state_bind(&bound,&bound_key,1,1,1,300+i,TEST_PACKAGE_UID,511+i,NULL)==0;
		}
		bound_key.activity=99;errno=0;
		TEST(all&&confd_saved_state_bind(&bound,&bound_key,1,1,1,399,TEST_PACKAGE_UID,599,NULL)<0&&errno==E2BIG,
			"an application binds only so many activities with nothing saved");
		TEST(all&&!confd_saved_state_reclaim(&bound,state_writer_kept,&left),"a bound activity stays while its process runs");
		while(all&&confd_saved_state_reclaim(&bound,state_writer_left,&left))reclaimed++;
		TEST(all&&reclaimed==CONFD_SAVED_STATE_MAX_APP_BOUND-1U&&
			confd_saved_state_bind(&bound,&bound_key,1,1,1,399,TEST_PACKAGE_UID,599,NULL)==0,
			"processes that left give their activities back");
		confd_saved_state_fini(&bound);
		TEST(all&&confd_saved_state_init(&bound,QUOTA_FILE)==0&&!bound.records,"an activity with nothing saved is not stored");
		TEST(all&&state_store(&bound,TEST_PACKAGE_UID,1,1,1)==0&&!confd_saved_state_reclaim(&bound,state_writer_left,&left),
			"a saved state outlives its process");
		confd_saved_state_fini(&bound);unlink(QUOTA_FILE);unlink(QUOTA_FILE ".bak");
	}
	{
		confd_saved_state_store old={0};
		confd_saved_state_key old_key={TEST_PACKAGE_UID,1,1,1};
		bool loaded;
		unlink(QUOTA_FILE);unlink(QUOTA_FILE ".bak");
		loaded=state_write_old(QUOTA_FILE,32)&&confd_saved_state_init(&old,QUOTA_FILE)==0;
		errno=0;
		TEST(loaded&&state_store(&old,TEST_PACKAGE_UID,1,1,99)<0&&errno==E2BIG&&state_store(&old,TEST_PACKAGE_UID+1,1,1,1)==0,
			"a store from before the shares loads and holds up only the package over its own");
		TEST(loaded&&confd_saved_state_drop(&old,&old_key,0,0,0,0)==0,"and what is over can be dropped");
		confd_saved_state_fini(&old);unlink(QUOTA_FILE);unlink(QUOTA_FILE ".bak");
	}
	{
		confd_saved_state_store deleted={0},deleted_retry={0},deleted_recovered={0};
		confd_saved_state_key deleted_key={1000,9400,4,1};
		ipcbus_value*value=ipcbus_value_map(),*deleted_copy=NULL;uint64_t deleted_revision=0;
		if(value)ipcbus_value_set(value,"value",ipcbus_value_string("remove"));
		unlink(QUOTA_FILE);unlink(QUOTA_FILE ".bak");
		TEST(confd_saved_state_init(&deleted,QUOTA_FILE)==0&&
			confd_saved_state_bind(&deleted,&deleted_key,1,1,1,30,1000,701,NULL)==0&&
			confd_saved_state_arm(&deleted,&deleted_key,1,1,30,1000,701,NULL)==0,
			"app deletion setup accepts a checkpoint");
		{
			ipcbus_writer w;ipcbus_writer_init(&w,NULL,0);ipcbus_value_write(value,&w);
			TEST(confd_saved_state_commit(&deleted,&deleted_key,1,1,0,1,
				ipcbus_view_root(w.buf,w.len,NULL),30,1000,701,&deleted_revision)==0,
				"app deletion setup commits a checkpoint");
			ipcbus_writer_fini(&w);
		}
		setenv("CONFD_SAVED_STATE_FAIL_BACKUP","1",1);
		TEST(confd_saved_state_drop_app(&deleted,1000,9400)<0&&errno==EIO,
			"app deletion reports a backup refresh failure after current removal");
		unsetenv("CONFD_SAVED_STATE_FAIL_BACKUP");
		confd_saved_state_fini(&deleted);
		TEST(confd_saved_state_init(&deleted_retry,QUOTA_FILE)==0&&
			confd_saved_state_drop_app(&deleted_retry,1000,9400)==0&&
			access(QUOTA_FILE ".pending",F_OK)<0&&errno==ENOENT,
			"restarting and retrying app deletion refreshes a stale backup");
		confd_saved_state_fini(&deleted_retry);
		{
			int fd=open(QUOTA_FILE,O_WRONLY|O_TRUNC|O_CLOEXEC);
			if(fd>=0){(void)write(fd,"{broken",7);close(fd);}
		}
		TEST(confd_saved_state_init(&deleted_recovered,QUOTA_FILE)==0&&
			confd_saved_state_read(&deleted_recovered,&deleted_key,1,30,1000,701,
				&schema,&generation,&deleted_revision,&deleted_copy)==0&&!deleted_copy,
			"deleted app state is absent from backup recovery");
		ipcbus_value_free(deleted_copy);confd_saved_state_fini(&deleted_recovered);ipcbus_value_free(value);
		unlink(QUOTA_FILE);unlink(QUOTA_FILE ".bak");
	}
	{
		confd_saved_state_store stale={0},stale_recovered={0};
		confd_saved_state_key stale_key={1000,9402,4,1};
		ipcbus_value*value=ipcbus_value_map(),*stale_copy=NULL;
		unlink(QUOTA_FILE);unlink(QUOTA_FILE ".bak");unlink(QUOTA_FILE ".pending");
		if(value)ipcbus_value_set(value,"value",ipcbus_value_string("stale"));
		TEST(confd_saved_state_init(&stale,QUOTA_FILE)==0&&
			confd_saved_state_bind(&stale,&stale_key,1,1,1,32,1000,703,NULL)==0&&
			confd_saved_state_arm(&stale,&stale_key,1,1,32,1000,703,NULL)==0,
			"stale-backup setup accepts a checkpoint");
		{
			ipcbus_writer w;ipcbus_writer_init(&w,NULL,0);ipcbus_value_write(value,&w);
			(void)confd_saved_state_commit(&stale,&stale_key,1,1,0,1,
				ipcbus_view_root(w.buf,w.len,NULL),32,1000,703,NULL);
			ipcbus_writer_fini(&w);
		}
		TEST(confd_saved_state_drop_app(&stale,1000,9402)==0,
			"normal app deletion commits without an injected fault");
		confd_saved_state_fini(&stale);
		{
			int fd=open(QUOTA_FILE,O_WRONLY|O_TRUNC|O_CLOEXEC);
			if(fd>=0){(void)write(fd,"{broken",7);close(fd);}
		}
		TEST(confd_saved_state_init(&stale_recovered,QUOTA_FILE)==0&&
			confd_saved_state_read(&stale_recovered,&stale_key,1,32,1000,703,
				&schema,&generation,&revision,&stale_copy)==0&&!stale_copy,
			"normal deletion never revives state from a stale backup");
		ipcbus_value_free(stale_copy);confd_saved_state_fini(&stale_recovered);ipcbus_value_free(value);
		unlink(QUOTA_FILE);unlink(QUOTA_FILE ".bak");unlink(QUOTA_FILE ".pending");
	}
	{
		confd_saved_state_store cas={0};
		confd_saved_state_key cas_key={1000,9404,4,1};
		ipcbus_value*value=ipcbus_value_map(),*cas_copy=NULL;uint64_t cas_revision=0;
		int64_t cas_schema=0;uint64_t cas_generation=0;
		unlink(QUOTA_FILE);unlink(QUOTA_FILE ".bak");unlink(QUOTA_FILE ".pending");
		if(value)ipcbus_value_set(value,"value",ipcbus_value_string("cas"));
		TEST(confd_saved_state_init(&cas,QUOTA_FILE)==0&&
			confd_saved_state_bind(&cas,&cas_key,1,1,1,34,1000,705,NULL)==0&&
			confd_saved_state_arm(&cas,&cas_key,1,1,34,1000,705,NULL)==0,
			"clear CAS setup accepts a checkpoint");
		{
			ipcbus_writer w;ipcbus_writer_init(&w,NULL,0);ipcbus_value_write(value,&w);
			TEST(confd_saved_state_commit(&cas,&cas_key,1,1,0,1,
				ipcbus_view_root(w.buf,w.len,NULL),34,1000,705,&cas_revision)==0&&cas_revision==1,
				"clear CAS setup commits a checkpoint");
			ipcbus_writer_fini(&w);
		}
		TEST(confd_saved_state_drop_cas(&cas,&cas_key,1,0,34,1000,705)<0&&errno==EAGAIN&&
			confd_saved_state_read(&cas,&cas_key,1,34,1000,705,&cas_schema,&cas_generation,
				&cas_revision,&cas_copy)==0&&cas_copy&&cas_revision==1,
			"a stale clear CAS keeps the checkpoint");
		ipcbus_value_free(cas_copy);cas_copy=NULL;
		TEST(confd_saved_state_drop_cas(&cas,&cas_key,1,1,34,1000,705)==0&&
			confd_saved_state_read(&cas,&cas_key,1,34,1000,705,&cas_schema,&cas_generation,
				&cas_revision,&cas_copy)==0&&!cas_copy,
			"a matching clear CAS removes the checkpoint");
		ipcbus_value_free(cas_copy);confd_saved_state_fini(&cas);ipcbus_value_free(value);
		unlink(QUOTA_FILE);unlink(QUOTA_FILE ".bak");unlink(QUOTA_FILE ".pending");
	}
	{
		confd_saved_state_store stale={0},recovered={0};
		confd_saved_state_key stale_key={1000,9405,4,1};
		ipcbus_value*value=ipcbus_value_map(),*copy=NULL;int fd;int init_result;
		int64_t stale_schema=0;uint64_t stale_generation=0,stale_revision=0;
		unlink(QUOTA_FILE);unlink(QUOTA_FILE ".bak");unlink(QUOTA_FILE ".pending");
		if(value)ipcbus_value_set(value,"value",ipcbus_value_string("dirsync"));
		TEST(confd_saved_state_init(&stale,QUOTA_FILE)==0&&
			confd_saved_state_bind(&stale,&stale_key,1,1,1,35,1000,706,NULL)==0&&
			confd_saved_state_arm(&stale,&stale_key,1,1,35,1000,706,NULL)==0,
			"stale-backup fault setup accepts a checkpoint");
		{
			ipcbus_writer w;ipcbus_writer_init(&w,NULL,0);ipcbus_value_write(value,&w);
			TEST(confd_saved_state_commit(&stale,&stale_key,1,1,0,1,
				ipcbus_view_root(w.buf,w.len,NULL),35,1000,706,NULL)==0,
				"stale-backup fault setup commits a checkpoint");
			ipcbus_writer_fini(&w);
		}
		fd=open(QUOTA_FILE ".pending",O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0600);
		if(fd>=0){(void)write(fd,"pending",7);close(fd);}
		setenv("CONFD_SAVED_STATE_FAIL_DIRSYNC","final",1);
		TEST(confd_saved_state_drop_app(&stale,1000,9405)<0&&errno==EIO,
			"a directory-sync failure leaves the deletion fence pending");
		unsetenv("CONFD_SAVED_STATE_FAIL_DIRSYNC");confd_saved_state_fini(&stale);
		fd=open(QUOTA_FILE,O_WRONLY|O_TRUNC|O_CLOEXEC);
		if(fd>=0){(void)write(fd,"{broken",7);close(fd);}
		errno=0;init_result=confd_saved_state_init(&recovered,QUOTA_FILE);
		if(init_result==0)(void)confd_saved_state_read(&recovered,&stale_key,1,35,1000,706,
			&stale_schema,&stale_generation,&stale_revision,&copy);
		TEST(init_result<0&&errno==EINVAL&&copy==NULL&&access(QUOTA_FILE ".pending",F_OK)==0,
			"a stale backup cannot revive state after an existing clear fence");
		ipcbus_value_free(copy);confd_saved_state_fini(&recovered);ipcbus_value_free(value);
		unlink(QUOTA_FILE);unlink(QUOTA_FILE ".bak");unlink(QUOTA_FILE ".pending");
	}
	{
		confd_saved_state_store crash={0},crash_recovered={0};
		confd_saved_state_key crash_key={1000,9401,4,1};
		ipcbus_value*value=ipcbus_value_map();
		if(value)ipcbus_value_set(value,"value",ipcbus_value_string("crash"));
		unlink(QUOTA_FILE);unlink(QUOTA_FILE ".bak");unlink(QUOTA_FILE ".pending");
		TEST(confd_saved_state_init(&crash,QUOTA_FILE)==0&&
			confd_saved_state_bind(&crash,&crash_key,1,1,1,31,1000,702,NULL)==0&&
			confd_saved_state_arm(&crash,&crash_key,1,1,31,1000,702,NULL)==0,
			"backup retry crash setup accepts a checkpoint");
		{
			ipcbus_writer w;ipcbus_writer_init(&w,NULL,0);ipcbus_value_write(value,&w);
			TEST(confd_saved_state_commit(&crash,&crash_key,1,1,0,1,
				ipcbus_view_root(w.buf,w.len,NULL),31,1000,702,NULL)==0,
				"backup retry crash setup commits a checkpoint");
			ipcbus_writer_fini(&w);
		}
		setenv("CONFD_SAVED_STATE_FAIL_BACKUP","1",1);
		TEST(confd_saved_state_drop_app(&crash,1000,9401)<0&&errno==EIO,
			"backup retry crash leaves a pending refresh marker");
		unsetenv("CONFD_SAVED_STATE_FAIL_BACKUP");
		setenv("CONFD_SAVED_STATE_FAIL_DIRSYNC","final",1);
		TEST(confd_saved_state_drop_app(&crash,1000,9401)<0&&errno==EIO&&
			access(QUOTA_FILE ".pending",F_OK)==0,
			"a second marker write fault preserves the pending deletion fence");
		unsetenv("CONFD_SAVED_STATE_FAIL_DIRSYNC");confd_saved_state_fini(&crash);
		{
			int fd=open(QUOTA_FILE,O_WRONLY|O_TRUNC|O_CLOEXEC);
			if(fd>=0){(void)write(fd,"{broken",7);close(fd);}
		}
		errno=0;
		TEST(confd_saved_state_init(&crash_recovered,QUOTA_FILE)<0&&errno==EINVAL&&
			access(QUOTA_FILE ".pending",F_OK)==0,
			"a crashed backup refresh fails closed instead of reviving removed state");
		confd_saved_state_fini(&crash_recovered);ipcbus_value_free(value);
		unlink(QUOTA_FILE);unlink(QUOTA_FILE ".bak");unlink(QUOTA_FILE ".pending");
	}
	{
		confd_saved_state_store pending={0},pending_recovered={0};
		confd_saved_state_key pending_key={1000,9403,4,1};
		ipcbus_value*value=ipcbus_value_map(),*pending_copy=NULL;
		unlink(QUOTA_FILE);unlink(QUOTA_FILE ".bak");unlink(QUOTA_FILE ".pending");
		if(value)ipcbus_value_set(value,"value",ipcbus_value_string("pending"));
		TEST(confd_saved_state_init(&pending,QUOTA_FILE)==0&&
			confd_saved_state_bind(&pending,&pending_key,1,1,1,33,1000,704,NULL)==0&&
			confd_saved_state_arm(&pending,&pending_key,1,1,33,1000,704,NULL)==0,
			"pending-current recovery setup accepts a checkpoint");
		{
			ipcbus_writer w;ipcbus_writer_init(&w,NULL,0);ipcbus_value_write(value,&w);
			(void)confd_saved_state_commit(&pending,&pending_key,1,1,0,1,
				ipcbus_view_root(w.buf,w.len,NULL),33,1000,704,NULL);
			ipcbus_writer_fini(&w);
		}
		setenv("CONFD_SAVED_STATE_FAIL_BACKUP","1",1);
		(void)confd_saved_state_drop_app(&pending,1000,9403);
		unsetenv("CONFD_SAVED_STATE_FAIL_BACKUP");confd_saved_state_fini(&pending);
		unlink(QUOTA_FILE);
		TEST(confd_saved_state_init(&pending_recovered,QUOTA_FILE)==0&&
			access(QUOTA_FILE ".pending",F_OK)==0&&
			confd_saved_state_read(&pending_recovered,&pending_key,1,33,1000,704,
				&schema,&generation,&revision,&pending_copy)==0&&pending_copy,
			"a missing current with pending marker recovers its complete backup");
		ipcbus_value_free(pending_copy);confd_saved_state_fini(&pending_recovered);ipcbus_value_free(value);
		unlink(QUOTA_FILE);unlink(QUOTA_FILE ".bak");unlink(QUOTA_FILE ".pending");
	}
	{
		confd_saved_state_store rebind={0};
		confd_saved_state_key rebind_key={1000,9200,2,1};
		bool old_rejected,new_ok;
		unlink(QUOTA_FILE);unlink(QUOTA_FILE ".bak");
		old_rejected=confd_saved_state_init(&rebind,QUOTA_FILE)==0&&
			confd_saved_state_bind(&rebind,&rebind_key,1,1,1,10,1000,501,NULL)==0&&
			confd_saved_state_arm(&rebind,&rebind_key,1,1,10,1000,501,NULL)==0&&
			confd_saved_state_bind(&rebind,&rebind_key,1,1,2,11,1000,502,NULL)==0&&
			confd_saved_state_bind(&rebind,&rebind_key,1,1,1,10,1000,501,NULL)<0&&errno==ESTALE&&
			confd_saved_state_arm(&rebind,&rebind_key,1,2,10,1000,501,NULL)<0&&errno==ESTALE;
		new_ok=confd_saved_state_arm(&rebind,&rebind_key,2,2,11,1000,502,NULL)==0;
		TEST(old_rejected&&new_ok,"a rebooted runtime with a lower epoch takes over and fences the old writer");
		confd_saved_state_fini(&rebind);unlink(QUOTA_FILE);unlink(QUOTA_FILE ".bak");
	}
	{
		confd_saved_state_store interleave={0};
		confd_saved_state_key interleave_key={1000,9201,2,1};
		bool interleave_ok;
		unlink(QUOTA_FILE);unlink(QUOTA_FILE ".bak");
		interleave_ok=confd_saved_state_init(&interleave,QUOTA_FILE)==0&&
			confd_saved_state_bind(&interleave,&interleave_key,1,1,100,60,1000,610,NULL)==0&&
			confd_saved_state_bind_controller(&interleave,&interleave_key,1,1,200,61,0,0,NULL)==0&&
			confd_saved_state_bind(&interleave,&interleave_key,1,1,10,62,1000,611,NULL)==0&&
			confd_saved_state_arm(&interleave,&interleave_key,10,2,62,1000,611,NULL)==0&&
			confd_saved_state_bind_controller(&interleave,&interleave_key,1,1,5,63,0,0,NULL)==0;
		TEST(interleave_ok,"app and controller epochs interleave across lower-epoch restarts");
		confd_saved_state_fini(&interleave);unlink(QUOTA_FILE);unlink(QUOTA_FILE ".bak");
	}
	{
		confd_saved_state_store fenced={0};
		confd_saved_state_key fenced_key={1000,9250,2,1};
		confd_saved_state_key drop_key={1000,9254,2,1};
		bool replay_ok,drop_ok;
		unlink(QUOTA_FILE);unlink(QUOTA_FILE ".bak");
		replay_ok=confd_saved_state_init(&fenced,QUOTA_FILE)==0&&
			confd_saved_state_bind(&fenced,&fenced_key,1,1,1000,10,1000,501,NULL)==0&&
			confd_saved_state_bind(&fenced,&fenced_key,1,1,2000,11,1000,502,NULL)==0&&
			confd_saved_state_bind(&fenced,&fenced_key,1,1,3000,12,1000,503,NULL)==0&&
			confd_saved_state_bind(&fenced,&fenced_key,1,1,2000,11,1000,502,NULL)<0&&errno==ESTALE;
		drop_ok=confd_saved_state_bind(&fenced,&drop_key,1,1,1000,20,1000,601,NULL)==0&&
			confd_saved_state_bind(&fenced,&drop_key,1,1,2000,21,1000,602,NULL)==0&&
			confd_saved_state_bind(&fenced,&drop_key,1,1,3000,22,1000,603,NULL)==0&&
			confd_saved_state_drop_cas(&fenced,&drop_key,1,UINT64_MAX,21,1000,602)<0&&errno==ESTALE;
		TEST(replay_ok&&drop_ok,"non-consecutive handoffs fence stale bind and drop callers");
		confd_saved_state_fini(&fenced);unlink(QUOTA_FILE);unlink(QUOTA_FILE ".bak");
	}
	{
		confd_saved_state_store fence_limit={0};
		confd_saved_state_key fence_limit_key={1000,9251,2,1};
		bool limit_ok=true;
		unlink(QUOTA_FILE);unlink(QUOTA_FILE ".bak");
		if(confd_saved_state_init(&fence_limit,QUOTA_FILE)<0||
			confd_saved_state_bind(&fence_limit,&fence_limit_key,1,1,1,20,1000,510,NULL)<0)limit_ok=false;
		for(uint64_t epoch=2;limit_ok&&epoch<=9;epoch++)
			if(confd_saved_state_bind(&fence_limit,&fence_limit_key,1,1,epoch,20+epoch,1000,510+epoch,NULL)<0)limit_ok=false;
		errno=0;
		TEST(limit_ok&&confd_saved_state_bind(&fence_limit,&fence_limit_key,1,1,10,30,1000,520,NULL)<0&&errno==E2BIG,
			"fence history refuses an unsafe overflow");
		confd_saved_state_forget(&fence_limit,&fence_limit_key,state_writer_kept);
		TEST(limit_ok&&confd_saved_state_bind(&fence_limit,&fence_limit_key,1,1,10,30,1000,520,NULL)<0&&errno==E2BIG,
			"a writer that still runs stays fenced");
		confd_saved_state_forget(&fence_limit,&fence_limit_key,state_writer_left);
		TEST(limit_ok&&confd_saved_state_bind(&fence_limit,&fence_limit_key,1,1,8,28,1000,518,NULL)<0&&errno==ESTALE&&
			confd_saved_state_bind(&fence_limit,&fence_limit_key,1,1,10,30,1000,520,NULL)==0,
			"writers that left make room for the next one, and one that runs stays fenced");
		confd_saved_state_fini(&fence_limit);unlink(QUOTA_FILE);unlink(QUOTA_FILE ".bak");
	}
	{
		confd_saved_state_store reconnect={0};
		confd_saved_state_key reconnect_key={1000,9252,2,1};
		bool reconnect_ok=true;
		unlink(QUOTA_FILE);unlink(QUOTA_FILE ".bak");
		if(confd_saved_state_init(&reconnect,QUOTA_FILE)<0||
			confd_saved_state_bind(&reconnect,&reconnect_key,1,1,1,40,1000,540,NULL)<0)reconnect_ok=false;
		for(uint64_t bus=40;reconnect_ok&&bus<48;bus++){
			if(confd_saved_state_revoke(&reconnect,&reconnect_key,1,bus,1000,540+bus-40,NULL)<0)reconnect_ok=false;
			else if(bus<47&&confd_saved_state_bind(&reconnect,&reconnect_key,1,1,1,bus+1,1000,540+bus-39,NULL)<0)reconnect_ok=false;
		}
		errno=0;
		TEST(reconnect_ok&&confd_saved_state_bind(&reconnect,&reconnect_key,1,1,1,49,1000,549,NULL)<0&&errno==E2BIG,
			"a revoked writer cannot bypass fence capacity with a new bus");
		confd_saved_state_fini(&reconnect);unlink(QUOTA_FILE);unlink(QUOTA_FILE ".bak");
	}
	{
		confd_saved_state_store epoch_full={0};
		confd_saved_state_key epoch_full_key={1000,9253,2,1};
		bool full_ok=true;
		unlink(QUOTA_FILE);unlink(QUOTA_FILE ".bak");
		if(confd_saved_state_init(&epoch_full,QUOTA_FILE)<0||
			confd_saved_state_bind(&epoch_full,&epoch_full_key,1,1,1,70,1000,570,NULL)<0)full_ok=false;
		for(uint64_t bus=70;full_ok&&bus<78;bus++){
			if(confd_saved_state_revoke(&epoch_full,&epoch_full_key,1,bus,1000,570+bus-70,NULL)<0)full_ok=false;
			else if(bus<77&&confd_saved_state_bind(&epoch_full,&epoch_full_key,1,1,1,bus+1,1000,571+bus-70,NULL)<0)full_ok=false;
		}
		errno=0;
		TEST(full_ok&&confd_saved_state_bind(&epoch_full,&epoch_full_key,1,1,2,90,1000,590,NULL)<0&&errno==E2BIG,
			"a new epoch cannot install a writer after fence history fills");
		confd_saved_state_fini(&epoch_full);unlink(QUOTA_FILE);unlink(QUOTA_FILE ".bak");
	}
	{
		confd_saved_state_store schema_store={0};
		confd_saved_state_key schema_key={1000,9300,3,1};
		ipcbus_value*schema_copy=NULL;uint64_t schema_revision=0;
		unlink(QUOTA_FILE);unlink(QUOTA_FILE ".bak");
		TEST(confd_saved_state_init(&schema_store,QUOTA_FILE)==0&&
			confd_saved_state_bind(&schema_store,&schema_key,1,1,1,20,1000,601,NULL)==0&&
			confd_saved_state_arm(&schema_store,&schema_key,1,1,20,1000,601,NULL)==0&&
			confd_saved_state_bind(&schema_store,&schema_key,2,1,2,21,1000,602,&schema_revision)==0&&
			schema_revision==0&&confd_saved_state_read(&schema_store,&schema_key,2,21,1000,602,
				&schema,&generation,&schema_revision,&schema_copy)==0&&!schema_copy,
			"an incompatible schema starts a fresh checkpoint");
		ipcbus_value_free(schema_copy);confd_saved_state_fini(&schema_store);unlink(QUOTA_FILE);unlink(QUOTA_FILE ".bak");
	}
	{
		confd_saved_state_store users={0};
		confd_saved_state_key user_keys[]={{0,9350,2,1},{989,9350,2,1},{1000,9350,2,1},{989,9351,2,1}};
		ipcbus_value*value=ipcbus_value_map();
		bool stored=value&&ipcbus_value_set(value,"value",ipcbus_value_string("kept"))==0,kept[4]={0};
		unlink(QUOTA_FILE);unlink(QUOTA_FILE ".bak");
		stored=stored&&confd_saved_state_init(&users,QUOTA_FILE)==0;
		for(size_t i=0;stored&&i<4;i++){
			const uid_t user=user_keys[i].user;const uint64_t bus=60+i;const pid_t pid=(pid_t)(610+i);
			ipcbus_writer w;ipcbus_writer_init(&w,NULL,0);ipcbus_value_write(value,&w);
			stored=confd_saved_state_bind(&users,&user_keys[i],1,1,1,bus,user,pid,NULL)==0&&
				confd_saved_state_arm(&users,&user_keys[i],1,1,bus,user,pid,NULL)==0&&
				confd_saved_state_commit(&users,&user_keys[i],1,1,0,1,
					ipcbus_view_root(w.buf,w.len,NULL),bus,user,pid,NULL)==0;
			ipcbus_writer_fini(&w);
		}
		stored=stored&&confd_saved_state_drop_app(&users,CONFD_ANY_APP_USER,9350)==0;
		for(size_t i=0;stored&&i<4;i++){
			ipcbus_value*copy=NULL;
			uint64_t copy_revision=0;
			(void)confd_saved_state_snapshot(&users,&user_keys[i],&schema,&generation,&copy_revision,&copy);
			kept[i]=copy!=NULL;
			ipcbus_value_free(copy);
		}
		TEST(stored&&kept[0]&&!kept[1]&&!kept[2]&&kept[3],
			"removing an application drops its state for every user but root's");
		confd_saved_state_fini(&users);ipcbus_value_free(value);
		unlink(QUOTA_FILE);unlink(QUOTA_FILE ".bak");unlink(QUOTA_FILE ".pending");
	}
	{
		const char*temporary[]={"tmp.orphan","old.orphan","bak.tmp.orphan","bak.old.orphan",
			"pending.tmp.orphan","pending.old.orphan"};
		confd_saved_state_store live={0},sweep={0};
		confd_saved_state_key live_key={1000,9300,2,1};
		char name[256];int fd;bool live_ok,swept=true;size_t i;
		unlink(STATE_FILE);unlink(STATE_FILE ".bak");unlink(STATE_FILE ".pending");
		live_ok=confd_saved_state_init(&live,STATE_FILE)==0&&
			confd_saved_state_bind(&live,&live_key,1,1,30,1000,700,701,NULL)==0;
		confd_saved_state_fini(&live);
		if(rename(STATE_FILE,STATE_FILE ".bak")<0)live_ok=false;
		fd=open(STATE_FILE ".pending",O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0600);
		if(fd>=0){(void)write(fd,"pending",7);close(fd);}
		for(i=0;i<sizeof(temporary)/sizeof(temporary[0]);i++){
			snprintf(name,sizeof(name),"%s.%s",STATE_FILE,temporary[i]);
			fd=open(name,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0600);
			if(fd>=0){(void)write(fd,"orphan",6);close(fd);}else swept=false;
		}
		live_ok=live_ok&&confd_saved_state_init(&sweep,STATE_FILE)==0;
		confd_saved_state_fini(&sweep);
		for(i=0;i<sizeof(temporary)/sizeof(temporary[0]);i++){
			snprintf(name,sizeof(name),"%s.%s",STATE_FILE,temporary[i]);
			if(access(name,F_OK)==0)swept=false;
		}
		TEST(live_ok&&swept&&access(STATE_FILE,F_OK)==0&&access(STATE_FILE ".bak",F_OK)==0&&
			access(STATE_FILE ".pending",F_OK)==0,
			"startup removes every orphan checkpoint temporary but preserves live files");
		unlink(STATE_FILE);unlink(STATE_FILE ".bak");unlink(STATE_FILE ".pending");
		for(i=0;i<sizeof(temporary)/sizeof(temporary[0]);i++){
			snprintf(name,sizeof(name),"%s.%s",STATE_FILE,temporary[i]);unlink(name);
		}
	}
	printf("confd savedstate: %u checks, %u failures\n",passed+failed,failed);
	#undef TEST
}

static ipcbus_value*ipc_args_for(uid_t user,uint64_t app,uint64_t task,uint64_t activity,
	const ipcbus_value*payload,uint64_t command,uint64_t expected_revision){
	ipcbus_value*args=ipcbus_value_map();
	if(!args||ipcbus_value_set(args,"user",ipcbus_value_int(user))<0||
		ipcbus_value_set(args,"app",ipcbus_value_int(app))<0||
		ipcbus_value_set(args,"task",ipcbus_value_int(task))<0||
		ipcbus_value_set(args,"activity",ipcbus_value_int(activity))<0||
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

static ipcbus_value*ipc_args(const ipcbus_value*payload,uint64_t command,
	uint64_t expected_revision){
	return ipc_args_for(getuid(),77,9,4,payload,command,expected_revision);
}

static int state_property_path(uid_t user,uint64_t app,uint64_t task,uint64_t activity,
	char*path,size_t size){
	int length=snprintf(path,size,"%s/u%u/a%llu/t%llu/x%llu",CONF_SAVED_STATE_PATH,
		(unsigned)user,(unsigned long long)app,(unsigned long long)task,(unsigned long long)activity);
	return length<0||(size_t)length>=size?-1:0;
}

static int ipc_state_call(int bus,const char*method,ipcbus_value*args,
	ipcbus_result*result){
	int r=ipcbus_call_method(bus,CONF_SAVED_STATE_PATH,method,args,result);
	ipcbus_value_free(args);return r;
}

void confd_test_savedstate_ipc(int bus,void(*check)(bool,const char*)){
	ipcbus_value*payload=ipcbus_value_map();ipcbus_result result={0};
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
	{
		char path[IPCBUS_PATH_MAX];int64_t property_revision=0;
		state_property_path(getuid(),77,9,4,path,sizeof(path));
		r=ipcbus_read_property(bus,path,"State",&result);
		check(r==0&&ipcbus_view_type(result.value)==IPCBUS_TYPE_MAP&&
			ipcbus_view_type(ipcbus_view_get(result.value,"edit"))==IPCBUS_TYPE_STRING,
			"saved-state payload is exposed as a read-only property");
		ipcbus_result_release(bus,&result);
		r=ipcbus_read_property(bus,path,"Metadata",&result);
		check(r==0&&ipcbus_view_type(result.value)==IPCBUS_TYPE_MAP&&
			ipcbus_view_int(ipcbus_view_get(result.value,"revision"),&property_revision)&&property_revision==1,
			"saved-state metadata is exposed as a read-only property");
		ipcbus_result_release(bus,&result);
		errno=0;r=ipcbus_call_method(bus,CONF_SAVED_STATE_PATH,"ReadState",NULL,&result);
		check(r<0&&errno==ENOENT,"state reads do not require an action method");
		ipcbus_result_release(bus,&result);
	}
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
	{
		const char*parents[]={"system"};
		int ready[2]={-1,-1},go[2]={-1,-1},status_pipe[2]={-1,-1};
		pid_t child=-1;int status=255,child_code=-1;
		uint64_t editor_app=test_app_id("editor");
		check(conf_namespace_create(bus,"app/editor",1001,1001,0700,CONF_NAMESPACE_DEFAULT_QUOTA,
			parents,1,false)==0,"register an application namespace for saved-state identity");
		if(pipe(ready)==0&&pipe(go)==0&&pipe(status_pipe)==0)child=fork();
		if(child==0){
			char byte='x';int child_bus=-1,rogue_bus=-1,code=0;ipcbus_value*value=ipcbus_value_map(),*watch=NULL;ipcbus_result child_result={0},watch_result={0};
			close(ready[0]);close(go[1]);close(status_pipe[0]);
			if(setgid(1001)<0||setuid(1001)<0||(child_bus=ipcbus_create())<0||
				write(ready[1],&byte,1)!=1||read(go[0],&byte,1)!=1)_exit(1);
			watch=ipcbus_value_map();
			if(!watch||ipcbus_value_set(watch,"name",ipcbus_value_string("app/editor"))<0||
				ipcbus_call_method(child_bus,CONF_BUS_PATH,"WatchNamespace",watch,&watch_result)<0||watch_result.status<0)_exit(1);
			ipcbus_value_free(watch);ipcbus_result_release(child_bus,&watch_result);
			if(write(ready[1],&byte,1)!=1||read(go[0],&byte,1)!=1)_exit(1);
			if(value)ipcbus_value_set(value,"editor",ipcbus_value_string("private"));
			if(ipc_state_call(child_bus,"BindActivity",ipc_args_for(1001,editor_app,21,5,NULL,1,0),&child_result)<0||child_result.status<0)code=2;
			ipcbus_result_release(child_bus,&child_result);
			if(!code&&(ipc_state_call(child_bus,"ArmSave",ipc_args_for(1001,editor_app,21,5,NULL,1,0),&child_result)<0||child_result.status<0))code=3;
			ipcbus_result_release(child_bus,&child_result);
			if(!code&&(ipc_state_call(child_bus,"CommitSave",ipc_args_for(1001,editor_app,21,5,value,1,0),&child_result)<0||child_result.status<0))code=4;
			ipcbus_result_release(child_bus,&child_result);
			if(!code){
				int clear_result=ipc_state_call(child_bus,"DropActivity",ipc_args_for(1001,editor_app,21,5,NULL,1,0),&child_result);
				if(clear_result<0||child_result.status!=-EAGAIN)code=7;
				ipcbus_result_release(child_bus,&child_result);
			}
			if(!code){
				char property[IPCBUS_PATH_MAX];
				state_property_path(1001,editor_app,21,5,property,sizeof(property));
				if(ipcbus_read_property(child_bus,property,"State",&child_result)<0||child_result.status<0)code=6;
				ipcbus_result_release(child_bus,&child_result);
			}
			if(!code&&(rogue_bus=ipcbus_create())<0)code=8;
			if(!code){
				int rogue_result=ipc_state_call(rogue_bus,"BindActivity",
					ipc_args_for(1001,editor_app,21,5,NULL,2,0),&child_result);
				if(rogue_result>=0&&child_result.status!=-EACCES)code=8;
				ipcbus_result_release(rogue_bus,&child_result);
			}
			if(!code){
				int call_result=ipc_state_call(child_bus,"BindActivity",ipc_args_for(1001,
					test_app_id("other"),21,6,NULL,1,0),&child_result);
				if(call_result<0||child_result.status!=-EACCES)code=5;
			}
			ipcbus_result_release(child_bus,&child_result);ipcbus_value_free(value);
			if(rogue_bus>=0)ipcbus_destroy(rogue_bus);
			ipcbus_destroy(child_bus);
			(void)write(status_pipe[1],&code,sizeof(code));_exit(code?code:0);
		}
		if(child>0){
			char byte='x';
			close(ready[1]);close(go[0]);close(status_pipe[1]);
			if(read(ready[0],&byte,1)==1&&conf_namespace_register_client(bus,child,1001,"app/editor")==0){
				(void)write(go[1],&byte,1);(void)read(ready[0],&byte,1);
				ipcbus_value*broker_args=ipc_args_for(1001,editor_app,21,5,NULL,12,0);
				r=ipc_state_call(bus,"BindActivity",broker_args,&result);
				check(r==0&&result.status==0,"root broker first bind assigns the registered app owner bus");
				ipcbus_result_release(bus,&result);
				(void)write(go[1],&byte,1);(void)read(status_pipe[0],&child_code,sizeof(child_code));
			}
			(void)waitpid(child,&status,0);
		}
		check(child>0&&WIFEXITED(status)&&!WEXITSTATUS(status)&&child_code==0,
			"saved-state app identity rejects a same-UID unregistered app");
		{
			char path[IPCBUS_PATH_MAX];state_property_path(1001,editor_app,21,5,path,sizeof(path));
		{
			ipcbus_value*broker_args=ipc_args_for(1001,editor_app,21,5,NULL,1,0);
			if(broker_args)ipcbus_value_set(broker_args,"runtimeEpoch",ipcbus_value_int(12));
			r=ipc_state_call(bus,"BindActivity",broker_args,&result);
			check(r==0&&result.status==0,"desktop broker binds a newer restore epoch");
			ipcbus_result_release(bus,&result);
		}
			r=ipcbus_read_property(bus,path,"State",&result);
			check(r==0&&ipcbus_view_type(result.value)==IPCBUS_TYPE_MAP,
				"the registered desktop broker bus can read the app property");ipcbus_result_release(bus,&result);
			r=ipcbus_read_property(bus,path,"Metadata",&result);
			check(r==0&&ipcbus_view_type(result.value)==IPCBUS_TYPE_MAP,
				"the registered desktop broker bus can read app metadata");ipcbus_result_release(bus,&result);
			{
				ipcbus_value*args=ipc_args_for(1001,editor_app,21,5,NULL,13,0);
				ipcbus_value*controller_payload=ipcbus_value_map();
				if(args)ipcbus_value_set(args,"runtimeEpoch",ipcbus_value_int(13));
				if(args)ipcbus_value_set(args,"controller",ipcbus_value_bool(true));
				r=ipc_state_call(bus,"BindActivity",args,&result);
				check(r==0&&result.status==0,"controller save bind is explicitly authorized");
				ipcbus_result_release(bus,&result);
				args=ipc_args_for(1001,editor_app,21,5,NULL,13,0);
				if(args)ipcbus_value_set(args,"runtimeEpoch",ipcbus_value_int(13));
				if(args)ipcbus_value_set(args,"controller",ipcbus_value_bool(true));
				r=ipc_state_call(bus,"ArmSave",args,&result);
				check(r==0&&result.status==0,"controller save arm is authorized");
				ipcbus_result_release(bus,&result);
				if(controller_payload)ipcbus_value_set(controller_payload,"controller",ipcbus_value_string("save"));
				args=ipc_args_for(1001,editor_app,21,5,controller_payload,13,1);
				if(args)ipcbus_value_set(args,"runtimeEpoch",ipcbus_value_int(13));
				if(args)ipcbus_value_set(args,"controller",ipcbus_value_bool(true));
				r=ipc_state_call(bus,"CommitSave",args,&result);
				check(r==0&&result.status==0,"controller SaveState commits a durable checkpoint");
				ipcbus_result_release(bus,&result);ipcbus_value_free(controller_payload);
			}
			(void)conf_namespace_unregister_client(bus,child,1001);
			{
				ipcbus_value*args=ipc_args_for(1001,editor_app,22,6,NULL,20,0);
				if(args)ipcbus_value_set(args,"runtimeEpoch",ipcbus_value_int(20));
				if(args)ipcbus_value_set(args,"controller",ipcbus_value_bool(true));
				r=ipc_state_call(bus,"BindActivity",args,&result);
				check(r==0&&result.status==0,
					"controller restore creates a property after daemon state reset");
				ipcbus_result_release(bus,&result);
			}
			{
				ipcbus_value*args=ipc_args_for(1001,editor_app,21,5,NULL,14,0);
				if(args)ipcbus_value_set(args,"runtimeEpoch",ipcbus_value_int(14));
				if(args)ipcbus_value_set(args,"controller",ipcbus_value_bool(true));
				r=ipc_state_call(bus,"BindActivity",args,&result);
				check(r==0&&result.status==0,"controller RestoreState rebinds a new runtime");
				ipcbus_result_release(bus,&result);
				r=ipcbus_read_property(bus,path,"State",&result);
				check(r==0&&ipcbus_view_type(result.value)==IPCBUS_TYPE_MAP,
					"controller RestoreState reads the retained payload");
				ipcbus_result_release(bus,&result);
			}
			{
				pid_t sibling=fork();int sibling_status=255;
				if(sibling==0){int sibling_bus;ipcbus_result sibling_result={0};
					if(setgid(1001)<0||setuid(1001)<0||(sibling_bus=ipcbus_create())<0)_exit(1);
					if(ipcbus_read_property(sibling_bus,path,"State",&sibling_result)<0&&errno==EACCES){
						ipcbus_result_release(sibling_bus,&sibling_result);
						if(ipcbus_read_property(sibling_bus,path,"Metadata",&sibling_result)<0&&errno==EACCES)_exit(0);
					}
					ipcbus_result_release(sibling_bus,&sibling_result);ipcbus_destroy(sibling_bus);_exit(1);
				}
				if(sibling>0)waitpid(sibling,&sibling_status,0);
				check(sibling>0&&WIFEXITED(sibling_status)&&WEXITSTATUS(sibling_status)==0,
					"an unregistered same-UID sibling cannot read saved-state properties");
			}
			{
				ipcbus_value*args=ipc_args_for(1001,editor_app,21,5,NULL,15,0);
				if(args)ipcbus_value_set(args,"runtimeEpoch",ipcbus_value_int(15));
				if(args)ipcbus_value_set(args,"controller",ipcbus_value_bool(true));
				r=ipc_state_call(bus,"BindActivity",args,&result);ipcbus_result_release(bus,&result);
				args=ipc_args_for(1001,editor_app,21,5,NULL,15,0);
				if(args)ipcbus_value_set(args,"runtimeEpoch",ipcbus_value_int(15));
				if(args)ipcbus_value_set(args,"controller",ipcbus_value_bool(true));
				r=ipc_state_call(bus,"DropActivity",args,&result);
				check(r==0&&result.status==0,"controller ReclaimState drops the retained checkpoint");
				ipcbus_result_release(bus,&result);
			}
			check(conf_namespace_delete(bus,"app/editor")==0,"application removal reaches confd");
			errno=0;r=ipcbus_read_property(bus,path,"State",&result);
			check(r<0&&errno==ENOENT,"application removal drops all saved-state records");ipcbus_result_release(bus,&result);
		}
		for(size_t i=0;i<2;i++){
			if(ready[i]>=0)close(ready[i]);
			if(go[i]>=0)close(go[i]);
			if(status_pipe[i]>=0)close(status_pipe[i]);
		}
		if(child>0&&!WIFEXITED(status))waitpid(child,NULL,0);
	}
	ipcbus_value_free(payload);
}
