/* SPDX-License-Identifier: GPL-2.0-or-later */
#define TAG "fuse-test"
#include"../../fs/fuse/fuse-private.h"
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<kernel/task/task-api.h>
#include<kernel/fs/dcache.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<fcntl.h>
static bool check(bool good,const char*message);

static unsigned limit_reads,limit_writes,limit_forgets;
static unsigned reply_mode,read_flags,write_flags;
static int limit_rpc(fuse_super*super,const void*input,size_t size,void*output,size_t capacity,size_t*used){
	const fuse_in_header*in=input;
	fuse_out_header*out=output;
	void*body=(char*)out+sizeof(*out);
	size_t length=0;
	(void)super;(void)size;
	memset(output,0,capacity);
	switch(in->opcode){
		case FUSE_INIT:{
			fuse_init_out*init=body;
			*init=(fuse_init_out){.major=7,.minor=31,.flags=FUSE_MAX_PAGES,.max_pages=1,.max_write=61440};
			length=sizeof(*init);break;
		}
		case FUSE_GETATTR:{
			fuse_attr_out*attr=body;attr->attr=(fuse_attr){.ino=1,.mode=S_IFDIR|0755};
			length=sizeof(*attr);break;
		}
		case FUSE_LOOKUP:{
			fuse_entry_out*entry=body;entry->nodeid=2;entry->attr=(fuse_attr){.ino=2,.mode=S_IFREG|0644,.size=16384};
			length=sizeof(*entry);break;
		}
		case FUSE_OPEN:((fuse_open_out*)body)->fh=42;length=sizeof(fuse_open_out);break;
		case FUSE_READ:{
			const fuse_read_in*read=(const void*)(in+1);
			read_flags=read->flags;
			check(read->size<=4096&&read->fh==42,"MAX_PAGES=1 bounds each independent peer READ");
			length=reply_mode==2?0:reply_mode==8?1:read->size;
			memset(body,0x6a,length);limit_reads++;break;
		}
		case FUSE_WRITE:{
			const fuse_write_in*write=(const void*)(in+1);
			write_flags=write->flags;
			check(write->size<=4096&&write->fh==42,"MAX_PAGES=1 bounds each independent peer WRITE");
			((fuse_write_out*)body)->size=reply_mode==5?write->size+1:reply_mode==8?1:write->size;
			length=reply_mode==4?0:sizeof(fuse_write_out);limit_writes++;break;
		}
		default:break;
	}
	*out=(fuse_out_header){.len=sizeof(*out)+length,.unique=in->unique};*used=out->len;
	if(reply_mode==1)*used=out->len=sizeof(*out)-1;
	if(reply_mode==3||reply_mode==6)*used=out->len=capacity+1;
	if(reply_mode==7){out->error=-EIO;*used=out->len=sizeof(*out)+1;}
	return 0;
}
static int limit_forget(fuse_super*super,const void*input,size_t size){
	const fuse_in_header*in=input;
	(void)super;(void)size;
	if(in->opcode==FUSE_FORGET&&((const fuse_forget_in*)(in+1))->nlookup==1)limit_forgets++;
	return 0;
}
static void limit_put(fuse_transport*transport){(void)transport;}
static void limits_test(const char*driver){
	fuse_transport transport={.rpc=limit_rpc,.forget=limit_forget,.put=limit_put};
	filesystem*fs=filesystem_new();file*root=file_new(),*path=NULL,*child=NULL;
	fuse_super*super=zalloc(sizeof(*super));void*data=malloc(9000);size_t used=0;
	if(!fs||!root||!super||!data){check(false,"allocate page limit peer");goto out;}
	fs->drv=fs_driver_lookup(driver);fs->userdata=super;
	super->transport=&transport;super->next_unique=1;super->max_read=FUSE_MAX_READ;
	root->fs=filesystem_ref(fs);root->type=FILE_FOLDER;
	check(!fuse_start_init(super)&&super->max_pages==1,"negotiate page limits with an independent wire peer");
	if(!check(fs->drv->fs_mount(fs,root)==0,"construct a VFS handle using negotiated limits"))goto out;
	if(!check(fs->drv->fs_open(root,&path,"data",FILE_RW)==0,"look up the independent peer file"))goto out;
	if(!check(fs->drv->fs_open_file(path,&child,FILE_RW)==0,"open an independent peer description"))goto out;
	file_unref(path);path=NULL;
	child->flags=FILE_RW;limit_reads=limit_writes=limit_forgets=0;
	check(!file_read(child,data,9000,&used)&&used==9000&&limit_reads==3,"large kernel reads split into three negotiated requests");
	check(!file_write(child,data,9000,&used)&&used==9000&&limit_writes==3,"large kernel writes split into three negotiated requests");
	for(unsigned flags=0;flags<2;flags++){
		child->flags=FILE_RW|(flags?0:FILE_NONBLOCK|FILE_APPEND);
		unsigned expected=O_RDWR|(flags?0:O_NONBLOCK|O_APPEND);
		check(!file_read(child,data,1,&used)&&used==1&&read_flags==expected,
			"both transports encode current READ status flags");
		check(!file_pwrite(child,4,data,1)&&write_flags==expected,
			"both transports encode current positioned WRITE flags");
	}
	child->flags=FILE_RW;
	for(reply_mode=1;reply_mode<=8;reply_mode++){
		off_t position=child->pos;used=0;
		int r=reply_mode<=3?file_read(child,data,3,&used):file_write(child,data,3,&used);
		if(reply_mode==2)check(!r&&!used&&child->pos==position,"a header-only READ is a valid EOF");
		else if(reply_mode==8)check(!r&&used==1&&child->pos==position+1,"short WRITE counts are valid and advance only their bytes");
		else check(r==EPROTO&&!used&&child->pos==position,"malformed READ and WRITE lengths do not advance the description");
	}
	reply_mode=8;check(!file_read(child,data,3,&used)&&used==1,"short READ payloads return their actual byte count");reply_mode=0;
	file_unref(child);child=NULL;
	check(limit_forgets==1,"closing the peer file balances its lookup reference");
out:
	file_unref(path);file_unref(child);file_unref(root);
	if(fs&&fs->userdata==super)super=NULL;
	filesystem_unref(fs);free(super);free(data);
}

static unsigned passed,failed;
static bool check(bool good,const char*message){
	if(good)passed++;else{failed++;log_error("FAIL: %s",message);}
	return good;
}
static int fake_rpc(fuse_super*super,const void*input,size_t size,void*output,size_t capacity,size_t*used){
	const fuse_in_header*in=input;
	fuse_out_header*out=output;
	unsigned*mode=super->transport->private;
	check(size==sizeof(*in)+5&&in->len==size&&in->opcode==FUSE_LOOKUP&&in->nodeid==1&&
		!memcmp((const char*)in+sizeof(*in),"name",5),"encode complete lookup header and NUL-terminated name");
	check(capacity>=sizeof(*out)&&in->unique!=0,"allocate nonzero FUSE request identities");
	*out=(fuse_out_header){.len=sizeof(*out),.unique=in->unique,.error=-ENOENT};
	*used=sizeof(*out);
	if(*mode==1)out->unique++;
	if(*mode==2)out->len++;
	if(*mode==3)out->error=1;
	if(*mode==4)*used=sizeof(*out)-1;
	return 0;
}
typedef struct pending_call{
	fuse_super*super;
	completion done;
	int result;
}pending_call;
static int call_worker(void*data){
	pending_call*call=data;
	fuse_out_header out;
	call->result=fuse_call(call->super,FUSE_LOOKUP,1,NULL,0,"name",5,&out,sizeof(out),NULL);
	complete_all(&call->done);
	return call->result;
}
static int protocol_test(void){
	unsigned mode=0;
	fuse_transport transport={.rpc=fake_rpc,.private=&mode};
	fuse_super super={.transport=&transport,.next_unique=1,.initialized=true};
	fuse_out_header out;
	mutex_init(&super.lock,"fuse-test");
	for(mode=0;mode<5;mode++)check(fuse_call(&super,FUSE_LOOKUP,1,NULL,0,"name",5,&out,sizeof(out),NULL)==
		(mode?EPROTO:ENOENT),"decode daemon errors and reject malformed reply identity, size and status");
	check(fuse_call(&super,FUSE_LOOKUP,1,NULL,0,"name",SIZE_MAX,&out,sizeof(out),NULL)==E2BIG,
		"reject overflowing request lengths before allocation");
	return 0;
}

static void notification_test(file*device,fuse_super*super){
	filesystem*fs=filesystem_new();
	file*root=file_new(),*missing=NULL;
	if(!fs||!root){check(false,"allocate notification cache fixture");goto out;}
	fs->drv=fs_driver_lookup("tmpfs");fs->anonymous=true;
	root->fs=filesystem_ref(fs);root->type=FILE_FOLDER;root->flags=FILE_READ;
	if(!check(fs->drv&&!fs->drv->fs_mount(fs,root),"mount notification cache fixture"))goto out;
	super->fs=fs;
	check(file_lookup(root,&missing,"lost",FILE_READ)==ENOENT&&dcache_count(fs),"cache a name before a daemon notification");
	struct{fuse_out_header header;fuse_notify_inval_inode_out body;}inode={
		.header={.len=sizeof(inode),.error=FUSE_NOTIFY_INVAL_INODE},.body={.ino=1,.off=-1},
	};
	size_t written=0;
	check(!file_write(device,&inode,sizeof(inode),&written)&&written==sizeof(inode)&&!dcache_count(fs),
		"the FUSE device accepts INVAL_INODE and clears cached names");
	check(file_lookup(root,&missing,"lost",FILE_READ)==ENOENT,"repopulate a notified name");
	struct{fuse_out_header header;fuse_notify_inval_entry_out body;char name[5];}entry={
		.header={.len=sizeof(fuse_out_header)+sizeof(fuse_notify_inval_entry_out)+5,.error=FUSE_NOTIFY_INVAL_ENTRY},
		.body={.parent=1,.namelen=4},.name="lost",
	};
	check(!file_write(device,&entry,entry.header.len,&written)&&written==entry.header.len&&!dcache_count(fs),
		"the FUSE device accepts INVAL_ENTRY and clears cached names");
	check(file_lookup(root,&missing,"lost",FILE_READ)==ENOENT,"repopulate before malformed notification");
	entry.header.len--;
	check(file_write(device,&entry,entry.header.len,&written)==EINVAL&&!written&&dcache_count(fs),
		"malformed device notifications leave cached names intact");
out:
	super->fs=NULL;file_unref(missing);file_unref(root);filesystem_unref(fs);
}

static int abort_test(void){
	file*device=NULL;
	fuse_transport*transport=NULL;
	struct{fuse_super super;pending_call call;}*test=zalloc(sizeof(*test));
	task*worker=NULL;
	void*input=malloc(FUSE_MAX_REQUEST);
	size_t used=0;
	int r;
	if(!input||!test){free(input);free(test);return ENOMEM;}
	test->super.next_unique=1;test->super.initialized=true;
	test->call.super=&test->super;
	mutex_init(&test->super.lock,"fuse-test");
	completion_init(&test->call.done,"fuse-test-done");
	r=file_open(NULL,&device,"/dev/fuse",FILE_RW);
	check(!r,"open the real FUSE character device");
	if(r)goto out;
	r=fuse_dev_connect(device,&transport);
	check(!r,"attach a connection independently of the daemon file reference");
	if(r)goto out;
	test->super.transport=transport;
	fuse_forget_in forget={.nlookup=1};unsigned queued=0;bool records=true;
	for(;queued<1025;queued++)
		if(fuse_no_reply(&test->super,FUSE_FORGET,2,&forget,sizeof(forget)))break;
	check(queued==1025,"cleanup requests are not discarded by the normal request queue limit");
	for(unsigned i=0;i<queued;i++){
		if(file_read(device,input,FUSE_MAX_REQUEST,&used)||used!=sizeof(fuse_in_header)+sizeof(forget)||
			((fuse_in_header*)input)->opcode!=FUSE_FORGET)records=false;
	}
	check(records,"every queued FORGET reaches the daemon intact");
	for(queued=0;queued<1024;queued++)
		if(fuse_no_reply(&test->super,FUSE_FORGET,2,&forget,sizeof(forget)))break;
	check(queued==1024,"fill the foreground request queue with cleanup traffic");
	worker=task_create_kernel_ex("fuse-queued",call_worker,&test->call,TASK_PRIORITY_DEFAULT,false);
	if(!worker){r=ENOMEM;goto out;}
	r=task_start(worker);
	if(r){task_free(worker);worker=NULL;goto out;}
	task_yield();
	r=wait_for_completion_timeout(&test->call.done,100);
	check(r==ETIMEDOUT,"a foreground request waits for queue capacity instead of returning EAGAIN");
	completion_reinit(&test->call.done);test->call.result=0;
	records=true;
	bool lookup=false;
	for(unsigned i=0;i<1025&&!lookup;i++){
		r=file_read(device,input,FUSE_MAX_REQUEST,&used);
		if(r)records=false;
		else if(((fuse_in_header*)input)->opcode==FUSE_LOOKUP)lookup=true;
		else if(((fuse_in_header*)input)->opcode!=FUSE_FORGET)records=false;
	}
	check(records,"the daemon drains cleanup records after making queue space");
	check(lookup,
		"the waiting foreground request enters the freed slot");
	if(lookup){
		fuse_out_header reply={.len=sizeof(reply),.unique=((fuse_in_header*)input)->unique,.error=-ENOENT};
		size_t written=0;r=file_write(device,&reply,sizeof(reply),&written);
	}
	if(lookup)r=selftest_wait_completion(&test->call.done);
	check(lookup&&!r&&test->call.result==ENOENT,"the queued foreground request completes normally");
	if(worker){int code;r=task_join(worker,&code);worker=NULL;if(!r)r=code==ENOENT?0:code;}
	if(!r)notification_test(device,&test->super);
	completion_reinit(&test->call.done);test->call.result=0;
	worker=task_create_kernel_ex("fuse-pending",call_worker,&test->call,TASK_PRIORITY_DEFAULT,false);
	if(!worker){r=ENOMEM;goto out;}
	r=task_start(worker);
	if(r){task_free(worker);worker=NULL;goto out;}
	r=file_read(device,input,FUSE_MAX_REQUEST,&used);
	check(!r&&used==sizeof(fuse_in_header)+5,"a blocked caller publishes one complete daemon record");
	if(!r){
		fuse_out_header reply={.len=sizeof(reply),.unique=((fuse_in_header*)input)->unique+1};
		size_t written=0;
		check(file_write(device,&reply,sizeof(reply),&written)==ENOENT&&!written,"unknown response ids cannot complete another caller");
	}
	file_unref(device);device=NULL;
	r=selftest_wait_completion(&test->call.done);
	check(!r&&test->call.result==ENOTCONN,"daemon close aborts in-flight I/O without retaining caller storage");
	if(!r){int code;check(!task_join(worker,&code)&&code==ENOTCONN,"join the aborted caller");worker=NULL;}
	if(!r)check(fuse_call(&test->super,FUSE_LOOKUP,1,NULL,0,"name",5,input,FUSE_MAX_REQUEST,NULL)==ENOTCONN,
		"requests after disconnect fail immediately");
out:
	file_unref(device);
	if(transport&&!worker)transport->put(transport);
	if(worker)return ETIMEDOUT;
	free(input);free(test);
	return r;
}

typedef struct zero_threshold_wait{
	fuse_super*super;
	completion entered,done;
	int result;
}zero_threshold_wait;

static int zero_threshold_worker(void*data){
	zero_threshold_wait*wait=data;
	complete(&wait->entered);
	wait->result=fuse_no_reply(wait->super,FUSE_LOOKUP,FUSE_ROOT_ID,NULL,0);
	complete(&wait->done);
	return wait->result;
}

static void zero_threshold_test(void){
	enum{inventory_capacity=16};
	fuse_connection_info*inventory=calloc(inventory_capacity,sizeof(*inventory));
	fuse_connection_info info={0};
	fuse_transport*transport=NULL;
	fuse_super super={0};
	zero_threshold_wait wait={.super=&super};
	file*device=NULL;
	task*worker=NULL;
	uint64_t id=0;
	uint8_t*input=malloc(FUSE_MAX_REQUEST);
	size_t used=0,count;
	int code,r;
	bool started=false,joined=false;
	if(!check(inventory!=NULL&&input!=NULL,"allocate the FUSE connection buffers"))goto done;
	count=fuse_connection_inventory(inventory,inventory_capacity);
	if(!check(!file_open(NULL,&device,"/dev/fuse",FILE_RW),
		"open a real FUSE connection for zero-threshold admission"))goto done;
	count=fuse_connection_inventory(inventory,inventory_capacity);
	for(size_t index=0;index<MIN(count,inventory_capacity);index++)
		if(inventory[index].id>id)id=inventory[index].id;
	check(id&&fuse_connection_info_get(id,&info)==0&&info.connected,
		"identify the real connected FUSE queue");
	if(!id||!device)goto done;
	r=fuse_dev_connect(device,&transport);
	/* The device open is already a live connection; connect only for the core. */
	if(r==EBUSY){
		/* The selftest helper must connect before queueing requests. */
		transport=NULL;
	}
	if(!transport){
		check(false,"attach the real FUSE transport for zero threshold");
		goto done;
	}
	super.transport=transport,super.next_unique=1,super.initialized=true;
	r=fuse_connection_limits_set(id,1,0);
	check(r==0,"set a real FUSE queue to max_background=1 and threshold=0");
	if(r)goto done;
	{
		check(fuse_no_reply(&super,FUSE_LOOKUP,FUSE_ROOT_ID,NULL,0)==0,
			"fill the real FUSE queue before the zero-threshold wait");
	}
	completion_init(&wait.entered,"fuse-zero-threshold-entered");
	completion_init(&wait.done,"fuse-zero-threshold-done");
	worker=task_create_kernel_ex("fuse-zero-threshold",zero_threshold_worker,
		&wait,TASK_PRIORITY_DEFAULT,false);
	if(!worker||task_start(worker)!=0){
		if(worker)task_free(worker),worker=NULL;
		check(false,"start the zero-threshold queue waiter");
		goto done;
	}
	started=true;
	check(wait_for_completion_timeout(&wait.entered,100)==0,
		"zero-threshold worker starts on the real connection");
	check(wait_for_completion_timeout(&wait.done,100)==ETIMEDOUT,
		"a full real queue blocks with zero congestion threshold");
	r=file_read(device,input,FUSE_MAX_REQUEST,&used);
	check(!r&&used>=sizeof(fuse_in_header)&&
		((fuse_in_header*)input)->opcode==FUSE_LOOKUP,
		"drain the first real FUSE request to wake the waiter");
	check(selftest_wait_completion(&wait.done)==0&&wait.result==0,
		"zero threshold admits the waiter after the queue drains");
	r=file_read(device,input,FUSE_MAX_REQUEST,&used);
	check(!r&&used>=sizeof(fuse_in_header)&&
		((fuse_in_header*)input)->opcode==FUSE_LOOKUP,
		"the admitted zero-threshold request reaches the real daemon");
done:
	if(started&&!joined&&wait_for_completion_timeout(&wait.done,0)!=0&&device){
		file_unref(device),device=NULL;
	}
	if(started){
		joined=task_join(worker,&code)==0&&code==0;
		if(!joined)check(false,"join the zero-threshold queue waiter");
		worker=NULL;
	}
	if(worker)task_free(worker);
	if(transport)transport->put(transport);
	if(device)file_unref(device);
	free(input);
	free(inventory);
}

static int fuse_selftest(void){
	int r;
	passed=failed=0;
	protocol_test();
	zero_threshold_test();
	r=abort_test();
	if(!r){limits_test("fuse");limits_test("virtio-fs");}
	log_info("fuse self test done: %u passed, %u failed",passed,failed);
	return r?r:(failed?EIO:0);
}
REGISTER_DRIVER_SELFTEST(fuse,"fuse","FUSE framing, validation and disconnected callers",fuse_selftest,SELFTEST_DEFAULT);
