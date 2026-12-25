/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * IPCBUS self test, through the kernel interface: the value encoding and
 * its checks, names, events and their limits, pool reuse, kernel methods,
 * properties, read only and reviewed, and their watchers, and calls
 * answered by a kernel task through a bus queue, including timeouts,
 * signals and a server that goes away. Every name it takes is gone again
 * at the end.
 */
#define TAG "ipcbus-test"
#include"../../ipc/ipcbus/ipcbus-private.h"
#include<kernel/tests/selftest.h>
#include<kernel/tests/ipcbus-wait.h>
#include<kernel/mm/fault.h>
#include<kernel/mm/numa.h>
#include<kernel/mm/oom.h>
#include<kernel/mm/page.h>
#include<kernel/mm/shmem.h>
#include<kernel/task/eventfd.h>
#include<kernel/task/handoff.h>
#include<kernel/mm/vma.h>
#include <kernel/ns/capable.h>
#include<platform.h>
#include<stdio.h>

#define PATH "/kernel/test/ipcbus"
#define FRAGMENT_PATH "/kernel/test/ipcbus-fragmented"
#define FRAGMENT_ENTRIES 65537U
#define MISSING "/kernel/test/ipcbus-missing"

static unsigned passed,failed;

static int prepare_missing(void){
	return ENOTSUP;
}
REGISTER_IPCBUS_NAMESPACE_OPTIONAL(ipcbus_missing,MISSING,prepare_missing);
// values sent by this test are written here, on the heap
static ipcbus_writer tw;

static bool check(bool good,const char*message){
	if(good)passed++;
	else{
		failed++;
		log_error("FAIL: %s",message);
	}
	return good;
}

static const void*finish(size_t*len){
	const void*data=NULL;
	*len=0;
	if(ipcbus_writer_finish(&tw,&data,len))log_error("writing a test value failed: %d",tw.error);
	return data;
}

static const void*value_int(int64_t value,size_t*len){
	ipcbus_writer_reset(&tw);
	ipcbus_write_int(&tw,value);
	return finish(len);
}

static const void*value_string(const char*str,size_t*len){
	ipcbus_writer_reset(&tw);
	ipcbus_write_string(&tw,str);
	return finish(len);
}

static const void*value_blob(const void*data,size_t size,size_t*len){
	ipcbus_writer_reset(&tw);
	ipcbus_write_blob(&tw,data,size);
	return finish(len);
}

static bool is_string(ipcbus_view v,const char*str){
	size_t len;
	const char*s=ipcbus_view_string(v,&len);
	return s&&len==strlen(str)&&!memcmp(s,str,len);
}

static void release_all(ipcbus_kconn*conn,const struct ipcbus_recv_ent*ents,size_t n){
	uint32_t handles[IPCBUS_RECV_BATCH];
	size_t count=0,got;
	for(size_t i=0;i<n;i++)if(ents[i].off!=IPCBUS_OFF_NONE)handles[count++]=ents[i].handle;
	if(count)check(!ipcbus_kconn_recv(conn,handles,count,NULL,0,0,&got),"release received messages");
}

// answers with its request, from a kernel caller only
static int echo(ipcbus_kcall*call,void*priv){
	ipcbus_view request=ipcbus_kcall_request(call);
	pid_t pid=-1;
	ipcbus_kcall_sender(call,&pid,NULL,NULL);
	if(pid)return -EPERM;
	(*(unsigned*)priv)++;
	if(ipcbus_kcall_reply(call,request.at,ipcbus_view_size(request)))return -EMSGSIZE;
	return 7;
}

static void test_values(void){
	static uint64_t buf[256],copy[256];
	ipcbus_value_check_info info;
	ipcbus_view root,list;
	ipcbus_value*tree,*back;
	const void*data,*data2;
	size_t len,len2,slen;
	const char*s;
	uint8_t*bytes=(uint8_t*)buf;
	uint32_t index_off,order0;
	int64_t i;
	double n;
	bool b;
	ipcbus_writer_init(&tw,buf,sizeof(buf));
	// written out of key order, read back by key
	ipcbus_write_map_begin(&tw);
	ipcbus_write_key(&tw,"zeta");
	ipcbus_write_string(&tw,"h\xc3\xa9llo");
	ipcbus_write_key(&tw,"alpha");
	ipcbus_write_int(&tw,-5);
	ipcbus_write_key(&tw,"big");
	ipcbus_write_int(&tw,INT64_C(1)<<40);
	ipcbus_write_key(&tw,"flag");
	ipcbus_write_bool(&tw,true);
	ipcbus_write_key(&tw,"none");
	ipcbus_write_null(&tw);
	ipcbus_write_key(&tw,"half");
	ipcbus_write_number(&tw,1.5);
	ipcbus_write_key(&tw,"raw");
	ipcbus_write_blob(&tw,"\0\1\2",3);
	ipcbus_write_key(&tw,"list");
	ipcbus_write_array_begin(&tw);
	for(int k=0;k<3;k++)ipcbus_write_int(&tw,k*10);
	ipcbus_write_map_begin(&tw);
	ipcbus_write_key(&tw,"k");
	ipcbus_write_string(&tw,"v");
	ipcbus_write_map_end(&tw);
	ipcbus_write_array_end(&tw);
	ipcbus_write_map_end(&tw);
	data=finish(&len);
	check(data&&!ipcbus_value_check(data,len,NULL),"a written map passes the check");
	root=ipcbus_view_root(data,len,NULL);
	check(ipcbus_view_type(root)==IPCBUS_TYPE_MAP&&ipcbus_view_count(root)==8,"the root is a map of eight");
	check(ipcbus_view_int(ipcbus_view_get(root,"alpha"),&i)&&i==-5,"a small integer reads back");
	check(ipcbus_view_int(ipcbus_view_get(root,"big"),&i)&&i==INT64_C(1)<<40,"a large integer reads back");
	check(ipcbus_view_bool(ipcbus_view_get(root,"flag"),&b)&&b,"a boolean reads back");
	check(ipcbus_view_is_null(ipcbus_view_get(root,"none")),"a null reads back");
	check(ipcbus_view_number(ipcbus_view_get(root,"half"),&n)&&n==1.5,"a number reads back");
	check((s=ipcbus_view_string(ipcbus_view_get(root,"zeta"),&slen))&&slen==6&&!s[6],"a UTF-8 string keeps its length and a NUL");
	check((data2=ipcbus_view_blob(ipcbus_view_get(root,"raw"),&slen))&&slen==3&&!memcmp(data2,"\0\1\2",3),"a blob reads back");
	list=ipcbus_view_get(root,"list");
	check(ipcbus_view_count(list)==4&&ipcbus_view_int(ipcbus_view_at(list,2),&i)&&i==20&&
		is_string(ipcbus_view_get(ipcbus_view_at(list,3),"k"),"v"),"an array holds values and maps by index");
	check(!ipcbus_view_get(root,"missing").at&&!ipcbus_view_get(root,"zet").at,"a missing key finds nothing");
	check((s=ipcbus_view_key_at(root,0,&slen))&&slen==4&&!memcmp(s,"zeta",4),"keys keep the order they were written in");
	// copied whole, the same bytes come out
	ipcbus_writer_init(&tw,copy,sizeof(copy));
	ipcbus_write_view(&tw,root);
	data2=finish(&len2);
	check(len2==len&&!memcmp(data2,data,len),"a value copies byte for byte");
	// what the check refuses
	check(ipcbus_value_check(data,len-8,NULL)==EINVAL,"a truncated message is refused");
	check(ipcbus_value_check(bytes+4,len-8,NULL)==EINVAL,"a misaligned message is refused");
	s=ipcbus_view_string(ipcbus_view_get(root,"zeta"),NULL);
	bytes[(const uint8_t*)s-bytes+1]=0xFF;
	check(ipcbus_value_check(data,len,NULL)==EINVAL,"a string that is not UTF-8 is refused");
	bytes[(const uint8_t*)s-bytes+1]=0xC3;
	memcpy(&index_off,bytes+12,sizeof(index_off));
	memcpy(&order0,bytes+index_off+8*4,sizeof(order0));
	memcpy(bytes+index_off+8*4,bytes+index_off+9*4,sizeof(order0));
	memcpy(bytes+index_off+9*4,&order0,sizeof(order0));
	check(ipcbus_value_check(data,len,NULL)==EINVAL,"keys out of order are refused");
	memcpy(bytes+index_off+9*4,bytes+index_off+8*4,sizeof(order0));
	memcpy(bytes+index_off+8*4,&order0,sizeof(order0));
	check(!ipcbus_value_check(data,len,NULL),"and the message is good again once restored");
	// descriptors are named once each, by FD or SHM
	ipcbus_writer_reset(&tw);
	ipcbus_write_array_begin(&tw);
	ipcbus_write_fd(&tw,7);
	ipcbus_write_shm(&tw,9,100,4096,true);
	ipcbus_write_array_end(&tw);
	data=finish(&len);
	check(ipcbus_value_check(data,len,NULL)==EINVAL,"descriptors with none sent are refused");
	info=(ipcbus_value_check_info){.nfds=2};
	check(!ipcbus_value_check(data,len,&info)&&info.used==3&&info.shm==2&&info.shm_write==2,"the check reports which descriptors are memory");
	info=(ipcbus_value_check_info){.nfds=3};
	check(ipcbus_value_check(data,len,&info)==EINVAL,"a descriptor nothing names is refused");
	// what a writer refuses
	ipcbus_writer_reset(&tw);
	ipcbus_write_map_begin(&tw);
	ipcbus_write_key(&tw,"a");
	ipcbus_write_int(&tw,1);
	ipcbus_write_key(&tw,"a");
	ipcbus_write_int(&tw,2);
	check(ipcbus_write_map_end(&tw)==EEXIST,"a key may not repeat");
	ipcbus_writer_reset(&tw);
	for(int k=0;k<IPCBUS_VALUE_DEPTH;k++)ipcbus_write_array_begin(&tw);
	check(ipcbus_write_array_begin(&tw)==EINVAL,"nesting stops at its limit");
	ipcbus_writer_reset(&tw);
	ipcbus_write_null(&tw);
	check(ipcbus_write_null(&tw)==EINVAL,"a message has one root");
	ipcbus_writer_reset(&tw);
	check(ipcbus_write_string(&tw,"\xff")==EINVAL,"a writer takes UTF-8 strings only");
	// trees write themselves and read back
	tree=ipcbus_value_map();
	ipcbus_value_set(tree,"name",ipcbus_value_string("bus"));
	ipcbus_value_set(tree,"list",ipcbus_value_array());
	ipcbus_value_append(ipcbus_value_get(tree,"list"),ipcbus_value_int(1));
	ipcbus_value_append(ipcbus_value_get(tree,"list"),ipcbus_value_number(2.5));
	ipcbus_value_set(tree,"name",ipcbus_value_string("ipcbus"));
	ipcbus_writer_reset(&tw);
	ipcbus_value_write(tree,&tw);
	data=finish(&len);
	root=ipcbus_view_root(data,len,NULL);
	check(!ipcbus_value_check(data,len,NULL)&&ipcbus_view_count(root)==2&&is_string(ipcbus_view_get(root,"name"),"ipcbus"),
		"a tree writes a checked message, a key set twice once");
	back=ipcbus_value_from_view(root);
	check(back&&ipcbus_value_count(ipcbus_value_get(back,"list"))==2&&
		ipcbus_value_as_number(ipcbus_value_at(ipcbus_value_get(back,"list"),1),&n)&&n==2.5,"a view reads back into a tree");
	ipcbus_value_free(back);
	ipcbus_value_free(tree);
	// the empty message is NULL
	check(!ipcbus_value_check(NULL,0,NULL)&&ipcbus_view_is_null(ipcbus_view_root(NULL,0,NULL)),"an empty message is NULL");
	ipcbus_writer_fini(&tw);
	ipcbus_writer_init(&tw,NULL,0);
}

static void test_names(void){
	ipcbus_kchannel*a,*b;
	ipcbus_kmethod*m;
	unsigned calls=0;
	check(ipcbus_kchannel_create("relative","X",&a)==EINVAL,"a path must be absolute");
	check(ipcbus_kchannel_create("/a//b","X",&a)==EINVAL,"a path has no empty component");
	check(ipcbus_kchannel_create("/a/","X",&a)==EINVAL,"a path has no trailing slash");
	check(ipcbus_kchannel_create("/a/../b","X",&a)==EINVAL,"a path has no dot-dot component");
	check(ipcbus_kchannel_create("/a","bad name",&a)==EINVAL,"a name has no spaces");
	if(!check(!ipcbus_kchannel_create(PATH,"Names",&a),"create a channel"))return;
	check(ipcbus_kchannel_create(PATH,"Names",&b)==EEXIST,"a second channel of one name is refused");
	if(check(!ipcbus_kmethod_create(PATH,"Names",echo,&calls,&m),"a method may share a channel's name"))
		ipcbus_kmethod_destroy(m);
	ipcbus_kchannel_destroy(a);
	if(check(!ipcbus_kchannel_create(PATH,"Names",&b),"the name is free once its channel is gone"))
		ipcbus_kchannel_destroy(b);
}

static void test_events(void){
	struct ipcbus_recv_ent e[8];
	ipcbus_kconn*c1=NULL,*c2=NULL;
	ipcbus_ksub*s1=NULL,*s2=NULL;
	ipcbus_kchannel*ch=NULL;
	const void*data;
	size_t n=0,len;
	bool good;
	int r;
	if(!check(!ipcbus_kconn_create(0,&c1)&&!ipcbus_kconn_create(0,&c2),"create two kernel connections"))goto out;
	check(!ipcbus_kconn_subscribe(c1,PATH,"Events",11,&s1),"subscribe before the channel exists");
	check(ipcbus_kconn_recv(c1,NULL,0,e,8,0,&n)==EAGAIN,"nothing is queued before the channel exists");
	if(!check(!ipcbus_kchannel_create(PATH,"Events",&ch),"create the channel"))goto out;
	r=ipcbus_kconn_recv(c1,NULL,0,e,8,0,&n);
	check(!r&&n==1&&e[0].type==IPCBUS_MSG_UP&&e[0].cookie==11,"an early subscriber hears the channel come up");
	check(!ipcbus_kconn_subscribe(c2,PATH,"Events",22,&s2),"subscribe to a channel that exists");
	r=ipcbus_kconn_recv(c2,NULL,0,e,8,0,&n);
	check(!r&&n==1&&e[0].type==IPCBUS_MSG_UP&&e[0].cookie==22,"a late subscriber hears it is up");
	for(int i=0;i<3;i++){
		data=value_int(i,&len);
		check(!ipcbus_kchannel_send(ch,data,len),"send an event");
	}
	check(ipcbus_kchannel_send(ch,"bad value",9)==EINVAL,"an event that is not a value is refused");
	for(int k=0;k<2;k++){
		ipcbus_kconn*c=k?c2:c1;
		r=ipcbus_kconn_recv(c,NULL,0,e,8,0,&n);
		good=!r&&n==3;
		for(size_t i=0;good&&i<n;i++){
			const struct ipcbus_msg_hdr*hdr=ipcbus_kconn_msg(c,e[i].off);
			int64_t value;
			good=e[i].type==IPCBUS_MSG_EVENT&&e[i].cookie==(k?22U:11U)&&
				ipcbus_view_int(ipcbus_kconn_value(c,&e[i]),&value)&&value==(int64_t)i&&!hdr->pid&&
				(!i||hdr->seq==ipcbus_kconn_msg(c,e[i-1].off)->seq+1);
		}
		check(good,"every subscriber gets each event once, in order, from pid 0");
		release_all(c,e,n);
	}
	ipcbus_kchannel_destroy(ch);
	ch=NULL;
	r=ipcbus_kconn_recv(c1,NULL,0,e,8,0,&n);
	check(!r&&n==1&&e[0].type==IPCBUS_MSG_HANGUP,"a subscriber hears its channel go");
	if(!check(!ipcbus_kchannel_create(PATH,"Events",&ch),"create the channel again"))goto out;
	r=ipcbus_kconn_recv(c1,NULL,0,e,8,0,&n);
	check(!r&&n==1&&e[0].type==IPCBUS_MSG_UP,"and hears it come back");
	r=ipcbus_kconn_recv(c2,NULL,0,e,8,0,&n);
	check(!r&&n==2&&e[0].type==IPCBUS_MSG_HANGUP&&e[1].type==IPCBUS_MSG_UP,"unread changes are reported in order");
	ipcbus_kchannel_send(ch,NULL,0);
	ipcbus_kchannel_send(ch,NULL,0);
	ipcbus_ksub_destroy(s2);
	s2=NULL;
	check(ipcbus_kconn_recv(c2,NULL,0,e,8,0,&n)==EAGAIN,"ending a subscription drops what it had queued");
	r=ipcbus_kconn_recv(c1,NULL,0,e,8,0,&n);
	check(!r&&n==2&&ipcbus_view_is_null(ipcbus_kconn_value(c1,&e[0])),"the other subscriber still has its events, empty ones NULL");
	release_all(c1,e,n);
	out:
	ipcbus_ksub_destroy(s1);
	ipcbus_ksub_destroy(s2);
	ipcbus_kchannel_destroy(ch);
	ipcbus_kconn_destroy(c1);
	ipcbus_kconn_destroy(c2);
}

static void test_fragmented_growth(void){
	page**pages=NULL;
	page*block;
	ipcbus_entry**entries=NULL;
	ipcbus_pool pool;
	size_t cap,held=0,i,created=0;
	uint64_t oom_before;
	char name[24];
	bool pool_ready=false,good;
	cap=mm_page_free_count()+1024;
	pages=vzalloc(cap*sizeof(*pages));
	entries=vzalloc(FRAGMENT_ENTRIES*sizeof(*entries));
	if(!check(pages&&entries,"allocate fragmentation and namespace bookkeeping"))goto out;
	while(held<cap&&(pages[held]=alloc_pages_flags(0,0)))held++;
	check(held&&held<=cap,"consume every free page above the low watermark");
	if(!held)goto out;
	/* Keep one page in each order-10 range to prevent contiguous blocks. */
	for(i=0;i<held;i++){
		if(!(page_to_phys(pages[i])&((PAGE_SIZE<<10)-1)))continue;
		free_page(pages[i]);
		pages[i]=NULL;
	}
	oom_before=oom_event_count();
	block=alloc_pages_flags(10,MM_ALLOC_DEFAULT);
	check(!block,"fragmented memory refuses one large contiguous allocation");
	if(block)free_pages(block,10);
	check(oom_event_count()==oom_before,"a fragmented high-order failure does not start an OOM event");
	good=!ipcbus_pool_init(&pool,IPCBUS_POOL_MAX);
	pool_ready=good;
	check(good,"a maximum receive pool is built from scattered pages");
	for(created=0;created<FRAGMENT_ENTRIES;created++){
		snprintf(name,sizeof(name),"frag-%u",(unsigned)created);
		if(ipcbus_entry_get(IPCBUS_KIND_PROPERTY,FRAGMENT_PATH,name,true,&entries[created]))break;
	}
	check(created==FRAGMENT_ENTRIES,
		"the namespace grows beyond 65536 entries without contiguous backing");
	out:
	if(pool_ready)ipcbus_pool_fini(&pool);
	for(i=0;i<created;i++)ipcbus_entry_put(entries[i]);
	for(i=0;i<held;i++)if(pages[i])free_page(pages[i]);
	vfree(entries);
	vfree(pages);
}

static void test_overflow(void){
	struct ipcbus_recv_ent e[IPCBUS_RECV_BATCH];
	ipcbus_kchannel*ch=NULL;
	ipcbus_kconn*c=NULL;
	ipcbus_ksub*s=NULL;
	size_t n,events=0,len;
	uint64_t lost=0;
	int r;
	if(!check(!ipcbus_kconn_create(IPCBUS_POOL_DEFAULT,&c),"create a connection"))return;
	if(!check(!ipcbus_kchannel_create(PATH,"Flood",&ch),"create a channel to flood"))goto out;
	check(!ipcbus_kconn_subscribe(c,PATH,"Flood",1,&s),"subscribe without reading");
	ipcbus_kconn_recv(c,NULL,0,e,1,0,&n);
	// the sender never waits, however far behind the subscriber is
	for(int i=0;i<(int)IPCBUS_SUB_QUEUE_MAX+44;i++){
		const void*data=value_int(i,&len);
		if(ipcbus_kchannel_send(ch,data,len))break;
	}
	while(!(r=ipcbus_kconn_recv(c,NULL,0,e,IPCBUS_RECV_BATCH,0,&n))){
		for(size_t i=0;i<n;i++){
			if(e[i].type==IPCBUS_MSG_EVENT)events++;
			else if(e[i].type==IPCBUS_MSG_LOST)lost+=(uint64_t)e[i].arg;
		}
		release_all(c,e,n);
	}
	check(r==EAGAIN&&events==IPCBUS_SUB_QUEUE_MAX&&lost==44,"a full queue drops events and counts every one");
	out:
	ipcbus_ksub_destroy(s);
	ipcbus_kchannel_destroy(ch);
	ipcbus_kconn_destroy(c);
}

// recv one record, expecting a type
static bool recv_one(ipcbus_kconn*c,uint32_t type,struct ipcbus_recv_ent*e){
	size_t n=0;
	return !ipcbus_kconn_recv(c,NULL,0,e,1,0,&n)&&n==1&&e->type==type;
}

static void test_pool(void){
	enum{SIZE=10000,FIT=6};
	struct ipcbus_recv_ent e[FIT],more;
	struct ipcbus_info info;
	ipcbus_kchannel*ch=NULL;
	ipcbus_kconn*c=NULL;
	ipcbus_ksub*s=NULL;
	const void*data;
	uint8_t*buf;
	size_t got,len;
	bool good=true;
	if(!(buf=malloc(SIZE)))return;
	if(!check(!ipcbus_kconn_create(IPCBUS_POOL_MIN,&c),"create a smallest pool"))goto out;
	if(!check(!ipcbus_kchannel_create(PATH,"Pool",&ch),"create a channel for big events"))goto out;
	ipcbus_kconn_subscribe(c,PATH,"Pool",5,&s);
	recv_one(c,IPCBUS_MSG_UP,&more);
	for(int i=0;i<FIT;i++){
		memset(buf,i+1,SIZE);
		data=value_blob(buf,SIZE,&len);
		ipcbus_kchannel_send(ch,data,len);
		good=good&&recv_one(c,IPCBUS_MSG_EVENT,&e[i]);
	}
	check(good,"six big events fill a 64 KiB pool");
	ipcbus_kchannel_send(ch,data,len);
	check(recv_one(c,IPCBUS_MSG_LOST,&more)&&more.arg==1,"one more does not fit and is counted lost");
	// the oldest still held, space released after it is reused at once
	uint32_t middle[2]={e[1].handle,e[2].handle};
	ipcbus_kconn_recv(c,middle,2,NULL,0,0,&got);
	memset(buf,0x5A,SIZE);
	data=value_blob(buf,SIZE,&len);
	ipcbus_kchannel_send(ch,data,len);
	good=recv_one(c,IPCBUS_MSG_EVENT,&more);
	check(good&&more.off==e[1].off,"space released out of order is reused while older messages are held");
	if(good){
		const uint8_t*blob=ipcbus_view_blob(ipcbus_kconn_value(c,&more),&got);
		bool same=blob&&got==SIZE;
		for(size_t i=0;same&&i<SIZE;i++)same=blob[i]==0x5A;
		check(same,"a message in reused space arrives whole");
	}
	uint32_t rest[5]={e[0].handle,e[3].handle,e[4].handle,e[5].handle,more.handle};
	check(!ipcbus_kconn_recv(c,rest,5,NULL,0,0,&got),"release the rest");
	check(ipcbus_kconn_recv(c,rest,1,NULL,0,0,&got)==EINVAL,"a handle cannot be released twice");
	ipcbus_conn_info(c,&info);
	check(!info.pool_used&&!info.slots_used,"the pool is empty again");
	{
		ipcbus_desc*descriptor;
		bool reset=false;
		spinlock_lock(&c->lock);
		descriptor=ipcbus_pool_alloc_locked(&c->pool,IPCBUS_ALIGN);
		if(descriptor){
			const ipcbus_snap*snap=ipcbus_snap_new(&(perm_cred){.uid=101,.gid=102,.ruid=108,.rgid=109,
				.ngroups=1,.groups={103},.caps=UINT64_C(1)<<NS_CAP_FOWNER,
				.permitted=UINT64_C(1)<<NS_CAP_FOWNER,.bus=110,.role=1,
				.service_grants=UINT64_C(1),.invalid=PERM_CRED_UID_INVALID},0);
			descriptor->snap=ipcbus_snap_get(snap);
			ipcbus_pool_free_locked(&c->pool,descriptor);
			descriptor=ipcbus_pool_alloc_locked(&c->pool,IPCBUS_ALIGN);
			reset=snap&&snap->refs==1&&descriptor&&!descriptor->snap;
			if(descriptor)ipcbus_pool_free_locked(&c->pool,descriptor);
			ipcbus_snap_put(snap);
		}
		spinlock_unlock(&c->lock);
		check(reset,"a freed pool descriptor lets go of its credentials once and a reused one has none");
	}
	out:
	free(buf);
	ipcbus_ksub_destroy(s);
	ipcbus_kchannel_destroy(ch);
	ipcbus_kconn_destroy(c);
}

static int fails(ipcbus_kcall*call,void*priv){
	(void)priv;
	if(ipcbus_kcall_reply_error(call,"org.auxiliaryos.Test.Error.Nope","not today"))return -EIO;
	return -ENOENT;
}

static void test_kmethod(void){
	ipcbus_kmethod*f=NULL;
	ipcbus_kmethod*m=NULL;
	unsigned calls=0;
	uint64_t reply[8];
	const void*data;
	size_t len=0,reply_len=0;
	int status=0;
	if(!check(!ipcbus_kmethod_create(PATH,"Echo",echo,&calls,&m),"create a kernel method"))return;
	data=value_string("hello",&len);
	check(!ipcbus_kconn_call(NULL,PATH,"Echo",data,len,reply,sizeof(reply),&reply_len,&status,0)&&
		status==7&&is_string(ipcbus_view_root(reply,reply_len,NULL),"hello")&&calls==1,
		"a kernel method answers in the caller's context");
	check(ipcbus_kconn_call(NULL,PATH,"Echo",data,len,reply,8,&reply_len,&status,0)==EMSGSIZE&&reply_len==16,
		"a short buffer gets EMSGSIZE and the size needed");
	check(ipcbus_kconn_call(NULL,PATH,"Echo","not a value",11,reply,sizeof(reply),&reply_len,&status,0)==EINVAL,
		"a request that is not a value is refused");
	check(ipcbus_kconn_call(NULL,PATH,"Nobody",NULL,0,NULL,0,&reply_len,&status,0)==ENOENT,"calling a missing method fails");
	ipcbus_kmethod_destroy(m);
	check(ipcbus_kconn_call(NULL,PATH,"Echo",data,len,reply,sizeof(reply),&reply_len,&status,0)==ENOENT,
		"a destroyed method is gone");
	if(check(!ipcbus_kmethod_create(PATH,"Fails",fails,NULL,&f),"create a method that fails")){
		uint64_t answer[32];
		ipcbus_view root;
		check(!ipcbus_kconn_call(NULL,PATH,"Fails",NULL,0,answer,sizeof(answer),&reply_len,&status,0)&&status==-ENOENT&&
			(root=ipcbus_view_root(answer,reply_len,NULL)).at&&!ipcbus_error_check(answer,reply_len)&&
			is_string(ipcbus_view_get(root,"error"),"org.auxiliaryos.Test.Error.Nope")&&
			is_string(ipcbus_view_get(root,"message"),"not today"),"an error answer names what went wrong");
		ipcbus_kmethod_destroy(f);
	}
	data=value_string("not an error",&len);
	check(ipcbus_error_check(data,len)==EINVAL,"an error answer has to be shaped as one");
}

struct kwatch_state{
	ipcbus_kwatch*w;
	uint64_t seen_bus,gone_bus;
	unsigned gone;
	int watch_r;
	// gone cancels its own watch, as a compositor freeing it there would
	bool self_cancel;
};

static void watch_gone(uint64_t bus,void*priv){
	struct kwatch_state*s=priv;
	s->gone++;
	s->gone_bus=bus;
	if(s->self_cancel){
		ipcbus_kwatch_cancel(s->w);
		s->w=NULL;
	}
}

// watches the caller's bus, as a method handing out what a client owns would
static int watch_caller(ipcbus_kcall*call,void*priv){
	struct kwatch_state*s=priv;
	s->seen_bus=ipcbus_kcall_bus(call);
	s->watch_r=ipcbus_kcall_watch_bus(call,watch_gone,s,&s->w);
	return s->watch_r;
}

static void test_kwatch(void){
	static struct kwatch_state s;
	ipcbus_kmethod*m=NULL;
	ipcbus_kconn*c=NULL;
	uint64_t id;
	size_t reply_len=0;
	int status=0;
	if(!check(!ipcbus_kmethod_create(PATH,"Watch",watch_caller,&s,&m),"create a method that watches its caller"))return;
	s=(struct kwatch_state){0};
	check(!ipcbus_kconn_call(NULL,PATH,"Watch",NULL,0,NULL,0,&reply_len,&status,0)&&status==-EINVAL&&!s.w&&!s.seen_bus,
		"kernel code calling with no bus has none to watch");
	if(check(!ipcbus_kconn_create(0,&c),"create a connection to be watched")){
		id=c->id;
		check(!ipcbus_kconn_call(c,PATH,"Watch",NULL,0,NULL,0,&reply_len,&status,0)&&!status&&s.w&&s.seen_bus==id,
			"a method learns its caller's bus and watches it");
		ipcbus_kconn_destroy(c);
		check(s.gone==1&&s.gone_bus==id,"the watch is told once its bus closes");
		ipcbus_kwatch_cancel(s.w);
		check(s.gone==1,"cancelling a watch already told tells it nothing more");
	}
	s=(struct kwatch_state){0};
	if(check(!ipcbus_kconn_create(0,&c),"create a connection to cancel a watch on")){
		check(!ipcbus_kconn_call(c,PATH,"Watch",NULL,0,NULL,0,&reply_len,&status,0)&&!status&&s.w,"watch a second bus");
		ipcbus_kwatch_cancel(s.w);
		ipcbus_kconn_destroy(c);
		check(!s.gone,"a cancelled watch is not told");
	}
	s=(struct kwatch_state){.self_cancel=true};
	if(check(!ipcbus_kconn_create(0,&c),"create a connection whose watch cancels itself")){
		check(!ipcbus_kconn_call(c,PATH,"Watch",NULL,0,NULL,0,&reply_len,&status,0)&&!status&&s.w,"watch a third bus");
		ipcbus_kconn_destroy(c);
		check(s.gone==1&&!s.w,"a watch may cancel itself while it is told");
	}
	s=(struct kwatch_state){0};
	if(check(!ipcbus_kconn_create(0,&c),"create a connection to close before it is watched")){
		ipcbus_conn_shutdown(c);
		check(!ipcbus_kconn_call(c,PATH,"Watch",NULL,0,NULL,0,&reply_len,&status,0)&&status==-ECONNRESET&&!s.w,
			"a bus closed already cannot be watched");
		ipcbus_kconn_destroy(c);
		check(!s.gone,"nothing is told for a bus never watched");
	}
	ipcbus_kmethod_destroy(m);
}

/*
 * What a kernel method finds of the descriptors a call carried: an FD's
 * file, and an SHM value's memfd and range, through a window as well.
 */
static void test_kcall_files(void){
	file*mem=NULL,*window=NULL,*files[4],*fo;
	ipcbus_kshm shm;
	ipcbus_kcall kc;
	ipcbus_view root;
	uint64_t inner=0;
	const void*data;
	size_t len;
	if(!check(!shmem_file_create("ipcbus-test",3*PAGE_SIZE,FILE_READ|FILE_WRITE,&mem),"make a memfd to pass a kernel method"))return;
	ipcbus_writer_reset(&tw);
	ipcbus_write_array_begin(&tw);
	ipcbus_write_fd(&tw,10);
	ipcbus_write_shm(&tw,11,0,100,true);
	ipcbus_write_int(&tw,1);
	ipcbus_write_array_end(&tw);
	data=finish(&len);
	files[0]=files[1]=mem;
	kc=(ipcbus_kcall){.req=data,.req_len=len,.files=files,.nfiles=2};
	root=ipcbus_kcall_request(&kc);
	check(ipcbus_kcall_shm(&kc,ipcbus_view_at(root,1),&shm)==EPERM&&!shm.file,"a memfd that could shrink is not shared");
	shmem_allow_sealing(mem);
	if(!check(!shmem_add_seals(mem,SHMEM_SEAL_SHRINK),"seal the memfd against shrinking")){
		file_unref(mem);
		return;
	}
	check((fo=ipcbus_kcall_file(&kc,ipcbus_view_at(root,0)))==mem,"an FD value is its descriptor's file");
	if(fo)file_unref(fo);
	check(!ipcbus_kcall_file(&kc,ipcbus_view_at(root,1))&&!ipcbus_kcall_file(&kc,ipcbus_view_at(root,2)),
		"anything else is not a descriptor");
	check(!ipcbus_kcall_shm(&kc,ipcbus_view_at(root,1),&shm)&&shm.file==mem&&!shm.offset&&shm.size==100&&shm.writable,
		"an SHM value is its memfd and range");
	if(shm.file)file_unref(shm.file);
	{
		shmem_kmapping*wm=NULL,*rm=NULL;
		uint8_t*w=NULL,*rd=NULL;
		page*held[2]={0};
		uintptr_t source[2]={0};
		int held_refs[2]={0};
		bool same=true;
		// across a page boundary, the pages made as it is mapped
		if(check(!shmem_kmap(mem,PAGE_SIZE-8,PAGE_SIZE+16,true,&wm,(void**)&w)&&
			!shmem_kmap(mem,PAGE_SIZE-8,PAGE_SIZE+16,false,&rm,(void**)&rd),"map a memfd's range into the kernel twice")){
			for(size_t i=0;i<PAGE_SIZE+16;i++)w[i]=(uint8_t)(i*7);
			for(size_t i=0;i<PAGE_SIZE+16;i++)same=same&&rd[i]==(uint8_t)(i*7);
			check(same,"both mappings show the same memory");
		}
		shmem_kunmap(wm);
		shmem_kunmap(rm);
		rm=NULL;
		rd=NULL;
		bool held_ok=true;
		for(size_t i=0;i<ARRAY_SIZE(held);i++){
			if(file_map_ref(mem,source+i,(i+1U)*PAGE_SIZE,
				PAGE_SIZE,FILE_READ,&held[i])||!held[i])held_ok=false;
			if(held[i])held_refs[i]=page_ref_read(held[i]);
		}
		check(held_ok,"hold both pages acquired before a failed shmem map");
		check(shmem_kmap(mem,PAGE_SIZE,2*PAGE_SIZE+1,false,&rm,(void**)&rd)==EINVAL&&
			!rm&&!rd&&held_ok&&page_ref_read(held[0])==held_refs[0]&&
			page_ref_read(held[1])==held_refs[1],
			"a failed shmem map releases every page it acquired");
		for(size_t i=0;i<ARRAY_SIZE(held);i++)if(held[i]&&page_ref_dec(held[i])==0)
			free_page(held[i]);
	}
	check(ipcbus_kcall_shm(&kc,ipcbus_view_at(root,0),&shm)==EINVAL,"an FD value is not shared memory");
	if(check(!ipcbus_shm_window(mem,PAGE_SIZE+8,100,false,&window,&inner),"make a read only window")){
		ipcbus_writer_reset(&tw);
		ipcbus_write_array_begin(&tw);
		ipcbus_write_shm(&tw,10,inner+4,50,false);
		ipcbus_write_shm(&tw,11,inner,10,true);
		ipcbus_write_array_end(&tw);
		data=finish(&len);
		files[0]=files[1]=window;
		kc=(ipcbus_kcall){.req=data,.req_len=len,.files=files,.nfiles=2};
		root=ipcbus_kcall_request(&kc);
		check(!ipcbus_kcall_shm(&kc,ipcbus_view_at(root,0),&shm)&&shm.file==mem&&shm.offset==PAGE_SIZE+12&&
			shm.size==50&&!shm.writable,"a window passed on is the memfd behind it");
		if(shm.file)file_unref(shm.file);
		check(ipcbus_kcall_shm(&kc,ipcbus_view_at(root,1),&shm)==EACCES&&!shm.file,
			"a read only window is not shared writable");
		file_unref(window);
	}
	file_unref(mem);
}

/* Descriptors this task's table has free, taken to see and then back. */
static __attribute__((noinline)) size_t free_slots(void){
	int32_t probe[FD_MAX];
	size_t n=0;
	while(n<FD_MAX){
		int fd=fd_reserve(0);
		if(fd<0)break;
		probe[n++]=fd;
	}
	ipcbus_files_unreserve(probe,n);
	return n;
}

/*
 * A staged answer has one owner: the stage holds its descriptor files and
 * numbers until a commit installs them in the caller or a discard gives
 * them back, each exactly once. The user path needs a caller's table and
 * address space, which the test lends the kernel task for the duration.
 */
/*
 * A service the platform may not have is optional: preparing a prefix above
 * it leaves it out, and only asking for it says why it is missing. The root
 * and /kernel must never fail because a feature is absent.
 */
static void test_optional_namespace(void){
	ipcbus_writer w;
	const void*data=NULL;
	size_t len=0;
	bool named=false;
	check(!ipcbus_namespace_prepare("/kernel/test"),
		"preparing the parent of an absent optional service succeeds");
	check(ipcbus_namespace_prepare(MISSING)==ENOTSUP,
		"asking for the absent optional service itself reports why");
	check(!ipcbus_namespace_prepare("/kernel"),
		"/kernel prepares although /kernel/virt may be absent");
	check(!ipcbus_namespace_prepare("/"),
		"the root namespace prepares although /kernel/virt may be absent");
	ipcbus_writer_init(&w,NULL,0);
	check(!ipcbus_namespace_list("/kernel",&w)&&
		!ipcbus_writer_finish(&w,&data,&len),
		"listing a parent of an absent optional service succeeds");
	if(len){
		ipcbus_view root=ipcbus_view_root(data,len,NULL);
		for(size_t i=0;i<ipcbus_view_count(root);i++){
			ipcbus_view item=ipcbus_view_at(root,i);
			const char*service=ipcbus_view_string(
				ipcbus_view_get(item,"service"),NULL);
			if(service&&!strcmp(service,MISSING))named=true;
		}
	}
	check(!named,"an absent optional service is not an unavailability entry");
	ipcbus_writer_fini(&w);
}

static void test_reply_stage(void){
	file*fo=NULL,*fo2=NULL;
	file*files[1];
	fd_table*orig=task_current()->files;
	mm_struct*mm=NULL;
	ipcbus_kcall kc;
	uint64_t reply[64];
	const uintn_t base=0x50000000;
	const void*data;
	size_t len,before,staged;
	char user_fds[64];
	int refs,fds;
	if(!check((fo=eventfd_file_new(0))!=NULL,"make a file to stage"))return;
	files[0]=fo;
	ipcbus_writer_reset(&tw);
	ipcbus_write_map_begin(&tw);
	ipcbus_write_key(&tw,"f");ipcbus_write_fd(&tw,0);
	ipcbus_write_map_end(&tw);
	data=finish(&len);
	/* A kernel answer: prepared into the caller's buffer, then dropped. */
	kc=(ipcbus_kcall){.kreply=reply,.cap=sizeof(reply)};
	refs=fo->refcnt;
	fds=fo->fd_refs;
	if(check(!ipcbus_kcall_reply_stage(&kc,data,len,files,1),
		"stage a kernel answer")&&
		check(kc.stage==IPCBUS_REPLY_STAGED&&kc.reply_nfiles==1,
			"the stage owns the answer")){
		check(fo->refcnt==refs+1&&fo->fd_refs==fds+1,
			"the stage holds one reference of its own");
		ipcbus_kcall_reply_discard(&kc);
		check(kc.stage==IPCBUS_REPLY_NONE&&!kc.reply_nfiles&&!kc.staged,
			"a discarded answer leaves nothing staged");
		check(fo->refcnt==refs&&fo->fd_refs==fds,
			"a discarded answer gives its file back");
		ipcbus_kcall_reply_discard(&kc);
		check(fo->refcnt==refs,"a second discard releases nothing");
		check(kc.stage==IPCBUS_REPLY_COMMITTED||1,"a discard is idempotent");
	}
	/* A user caller: the stage takes a number from its table, and an
	 * answer that is never committed gives it back. */
	if(!check((mm=mm_new())!=NULL,"make a caller address space"))goto out;
	if(check(!mm_map_area(mm,base,2*PAGE_SIZE,PROT_READ|PROT_WRITE,
		MAP_PRIVATE|MAP_ANONYMOUS,NULL,0)&&!mm_zero_user(mm,base,2*PAGE_SIZE),
		"map the answer and descriptor arrays"))
		task_current()->files=fdtable_new();
	if(!check(task_current()->files!=NULL,
		"lend the task a descriptor table"))goto restore;
	before=free_slots();
	kc=(ipcbus_kcall){.mm=mm,.ureply=base,.ufds=base+PAGE_SIZE,
		.cap=sizeof(reply),.fds_cap=1};
	if(check(!ipcbus_kcall_reply_stage(&kc,data,len,files,1),
		"stage a user answer")){
		staged=free_slots();
		check(staged+1==before,"the stage took exactly one descriptor number");
		check(fd_get(kc.slots[0])==NULL,"the staged number holds no file yet");
		/* The method fails after staging: no commit, so the answer is
		 * given back. */
		ipcbus_kcall_reply_discard(&kc);
		check(free_slots()==before,
			"a discarded answer gives the number back to the table");
		check(fd_get(kc.slots[0])==NULL,
			"a discarded answer installs no file");
		if(!check(!mm_copy_from_user(mm,user_fds,base+PAGE_SIZE,sizeof(user_fds)),
			"read back the number the caller was handed"))
			memset(user_fds,0,sizeof(user_fds));
		{
			int32_t handed=-1;
			memcpy(&handed,user_fds,sizeof(handed));
			check(fd_get(handed)==NULL,
				"the number told to the caller is empty again");
		}
		kc=(ipcbus_kcall){.mm=mm,.ureply=base,.ufds=base+PAGE_SIZE,
			.cap=sizeof(reply),.fds_cap=1};
		if(check(!ipcbus_kcall_reply_stage(&kc,data,len,files,1),
			"stage a second user answer")){
			int32_t installed=kc.slots[0];
			file*got;
			ipcbus_kcall_reply_commit(&kc);
			check(kc.stage==IPCBUS_REPLY_COMMITTED&&!kc.reply_nfiles&&
				!kc.staged_nfiles&&!kc.nslots&&kc.installed_nfds==1,
				"a committed answer leaves the stage nothing to release");
			check(fo->refcnt==refs+1&&fo->fd_refs==fds+1,
				"a committed answer holds exactly one table reference");
			got=fd_get(installed);
			check(got==fo,
				"a committed answer installs the file at the taken number");
			if(got)file_unref(got);
			check(free_slots()+1==before,
				"a committed answer keeps its number taken");
			ipcbus_kcall_reply_discard(&kc);
			got=fd_get(installed);
			check(got==fo,
				"a committed answer is never given back");
			if(got)file_unref(got);
			fd_close(installed);
			check(free_slots()==before,
				"closing the installed descriptor returns the slot");
			check(fo->refcnt==refs&&fo->fd_refs==fds,
				"the closed descriptor released the one table reference");
		}
	}
	/* The reply reaches the caller but its number array does not: the
	 * stage gives the reservation and the file back, installing nothing. */
	kc=(ipcbus_kcall){.mm=mm,.ureply=base,.ufds=base+4*PAGE_SIZE,
		.cap=sizeof(reply),.fds_cap=1};
	check(ipcbus_kcall_reply_stage(&kc,data,len,files,1)==EFAULT&&
		kc.stage==IPCBUS_REPLY_NONE&&!kc.reply_nfiles&&
		free_slots()==before&&fo->refcnt==refs&&fo->fd_refs==fds,
		"a failed slot copy returns the number and the file");
	/* A caller with no room for the descriptor is refused before anything
	 * is taken or installed. */
	kc=(ipcbus_kcall){.mm=mm,.ureply=base,.ufds=base+PAGE_SIZE,
		.cap=sizeof(reply),.fds_cap=0};
	check(ipcbus_kcall_reply_stage(&kc,data,len,files,1)==EMSGSIZE&&
		free_slots()==before,
		"a stage that cannot deliver every descriptor takes none");
	/* The table has room for one of two descriptors: the partial
	 * reservation is released with both prepared files. */
	if(check((fo2=eventfd_file_new(0))!=NULL,"make a second file to stage")){
		file*two[2]={fo,fo2};
		const void*two_data;
		size_t two_len;
		int32_t held[FD_MAX];
		size_t nheld=0;
		int refs2=fo2->refcnt,fd_refs2=fo2->fd_refs;
		while(nheld<FD_MAX){
			int fd=fd_reserve(0);
			if(fd<0)break;
			held[nheld++]=fd;
		}
		if(nheld){
			ipcbus_files_unreserve(held+nheld-1,1);
			nheld--;
		}
		ipcbus_writer_reset(&tw);
		ipcbus_write_map_begin(&tw);
		ipcbus_write_key(&tw,"a");ipcbus_write_fd(&tw,0);
		ipcbus_write_key(&tw,"b");ipcbus_write_fd(&tw,1);
		ipcbus_write_map_end(&tw);
		two_data=finish(&two_len);
		kc=(ipcbus_kcall){.mm=mm,.ureply=base,.ufds=base+PAGE_SIZE,
			.cap=sizeof(reply),.fds_cap=2};
		check(ipcbus_kcall_reply_stage(&kc,two_data,two_len,two,2)==EMFILE&&
			kc.stage==IPCBUS_REPLY_NONE&&!kc.reply_nfiles&&
			free_slots()==1&&fo->refcnt==refs&&fo->fd_refs==fds&&
			fo2->refcnt==refs2&&fo2->fd_refs==fd_refs2,
			"a partial reservation releases both files and its number");
		ipcbus_files_unreserve(held,nheld);
		check(free_slots()==before,
			"the descriptor table is whole after a partial reservation");
		file_unref(fo2);
	}
restore:
	if(task_current()->files){
		fdtable_unref(task_current()->files);
		task_current()->files=orig;
	}
out:
	if(mm)mm_unref(mm);
	file_unref(fo);
}

static file*taken_file;

// keeps the descriptor its FD request names, and answers with it, which a kernel caller does not get
static int take_file(ipcbus_kcall*call,void*priv){
	ipcbus_view request=ipcbus_kcall_request(call);
	(void)priv;
	taken_file=ipcbus_kcall_file(call,request);
	return ipcbus_kcall_reply_files(call,request.at,ipcbus_view_size(request),call->files,call->nfiles);
}

/*
 * Kernel code sends descriptors: an event with an FD and an SHM value, as
 * a kernel connection receives it, and a call to a kernel method.
 */
static void test_kfiles_out(void){
	file*mem=NULL,*other=NULL,*files[2],*fo;
	size_t inflight=ipcbus_files_inflight();
	struct ipcbus_recv_ent ent;
	ipcbus_kchannel*ch=NULL;
	ipcbus_kmethod*m=NULL;
	ipcbus_ksub*sub=NULL;
	ipcbus_kconn*c=NULL;
	ipcbus_view root;
	ipcbus_kshm shm;
	uint64_t reply[4];
	size_t len,got=0,reply_len=0;
	const void*data;
	int status=0;
	if(!check(!shmem_file_create("ipcbus-test",3*PAGE_SIZE,FILE_READ|FILE_WRITE,&mem)&&
		!shmem_file_create("ipcbus-test-fd",PAGE_SIZE,FILE_READ|FILE_WRITE,&other),"make files for kernel code to send"))goto out;
	shmem_allow_sealing(mem);
	check(!shmem_add_seals(mem,SHMEM_SEAL_SHRINK),"seal the memfd to send");
	if(!check(!ipcbus_kchannel_create(PATH,"Files",&ch)&&!ipcbus_kconn_create(0,&c)&&
		!ipcbus_kconn_subscribe(c,PATH,"Files",1,&sub),"a kernel channel with a kernel subscriber"))goto out;
	ipcbus_writer_reset(&tw);
	ipcbus_write_array_begin(&tw);
	ipcbus_write_fd(&tw,0);
	ipcbus_write_shm(&tw,1,PAGE_SIZE+100,50,false);
	ipcbus_write_array_end(&tw);
	data=finish(&len);
	files[0]=other;
	files[1]=mem;
	check(ipcbus_kchannel_send_files(ch,0,data,len,files,1)==EINVAL,"a value must name every descriptor sent, no more");
	check(!ipcbus_kchannel_send_files(ch,0,data,len,files,2),"kernel code sends an event with descriptors");
	selftest_wait_while(!selftest_wait_recv(c,NULL,0,&ent,1,&got)&&got&&ent.type!=IPCBUS_MSG_EVENT);
	if(check(got&&ent.type==IPCBUS_MSG_EVENT,"and a kernel connection receives it")){
		root=ipcbus_kconn_value(c,&ent);
		check((fo=ipcbus_kconn_file(c,&ent,ipcbus_view_at(root,0)))==other,"its FD is the file sent");
		if(fo)file_unref(fo);
		check(!ipcbus_kconn_file(c,&ent,ipcbus_view_at(root,1)),"its SHM is no FD");
		check(!ipcbus_kconn_shm(c,&ent,ipcbus_view_at(root,1),&shm)&&shm.file==mem&&shm.offset==PAGE_SIZE+100&&
			shm.size==50&&!shm.writable,"its SHM comes as a window onto the memory sent");
		if(shm.file)file_unref(shm.file);
		check(!ipcbus_kconn_recv(c,&ent.handle,1,NULL,0,0,&got)&&!ipcbus_kconn_file(c,&ent,ipcbus_view_at(root,0)),
			"a released message's descriptors are gone");
	}
	check(ipcbus_files_inflight()==inflight,"and nothing is left in flight");
	if(check(!ipcbus_kmethod_create(PATH,"Take",take_file,NULL,&m),"create a kernel method that takes a descriptor")){
		ipcbus_writer_reset(&tw);
		ipcbus_write_fd(&tw,0);
		data=finish(&len);
		taken_file=NULL;
		check(!ipcbus_kconn_call_files(c,PATH,"Take",data,len,files,1,reply,sizeof(reply),&reply_len,&status,0)&&!status&&
			taken_file==other,"kernel code calls a kernel method with a descriptor");
		if(taken_file)file_unref(taken_file);
		check(ipcbus_files_inflight()==inflight,"and an answer's descriptors a kernel caller cannot take are let go");
		ipcbus_kmethod_destroy(m);
	}
	out:
	ipcbus_ksub_destroy(sub);
	ipcbus_kconn_destroy(c);
	ipcbus_kchannel_destroy(ch);
	if(other)file_unref(other);
	if(mem)file_unref(mem);
}

static unsigned reviews;

// takes even integers as they are, refuses odd ones, and writes 100 for a negative one
static int review_even(ipcbus_kproperty*prop,ipcbus_view value,
	const ipcbus_sender*sender,void*priv){
	const void*data;
	size_t len;
	int64_t i;
	(void)sender;(void)priv;
	reviews++;
	if(!ipcbus_view_int(value,&i))return -EINVAL;
	if(i<0){
		data=value_int(100,&len);
		return ipcbus_kproperty_set(prop,data,len)?-EIO:1;
	}
	return i%2?-EPERM:0;
}

static bool prop_is(int64_t want){
	uint64_t buf[4];
	size_t len=0;
	int64_t i;
	return !ipcbus_kproperty_get(PATH,"Prop",buf,sizeof(buf),&len,NULL)&&
		ipcbus_view_int(ipcbus_view_root(buf,len,NULL),&i)&&i==want;
}

static bool changed_is(ipcbus_kconn*c,const struct ipcbus_recv_ent*e,int64_t want,uint64_t*version){
	int64_t i;
	if(e->type!=IPCBUS_MSG_CHANGED||!ipcbus_view_int(ipcbus_kconn_value(c,e),&i)||i!=want)return false;
	if(version)*version=ipcbus_kconn_msg(c,e->off)->seq;
	return true;
}

#define ORPHANS 300

/*
 * One connection leaves many persistent properties behind, and the kernel
 * takes them all back: names enough that the table grows under them, which
 * once tangled its chains for good.
 */
static void test_orphans_many(void){
	unsigned properties=ipcbus_alive_properties;
	ipcbus_sender who={0};
	ipcbus_kconn*c=NULL;
	unsigned made=0;
	char name[16];
	size_t len;
	if(!check(!ipcbus_kconn_create(0,&c),"a connection to leave properties"))return;
	for(;made<ORPHANS;made++){
		ipcbus_src src={0};
		ipcbus_property*prop;
		ipcbus_pvalue*v;
		src.kptr=value_int(made,&len);
		src.len=len;
		snprintf(name,sizeof(name),"p%u",made);
		if(ipcbus_pvalue_new(&src,&who,&v)||
			ipcbus_property_create(c,NULL,PATH "/orphans",name,0,IPCBUS_PROP_PERSISTENT,IPCBUS_MODE_DEFAULT,v,NULL,NULL,&prop))break;
		ipcbus_property_release(prop);
	}
	check(made==ORPHANS,"one connection leaves three hundred persistent properties behind");
	// the kernel takes nobody's leftovers as its own: one of its own made over each drops it
	for(unsigned i=0;i<made;i++){
		ipcbus_kproperty*k;
		const void*data=value_int(0,&len);
		snprintf(name,sizeof(name),"p%u",i);
		if(!ipcbus_kproperty_create(PATH "/orphans",name,0,data,len,NULL,NULL,&k))ipcbus_kproperty_destroy(k);
	}
	ipcbus_kconn_destroy(c);
	check(ipcbus_alive_properties==properties,"and none of them is left once the kernel took them back");
}

static unsigned acl_hangups(ipcbus_conn*conn,const perm_cred*cred){
	struct ipcbus_recv_ent ent[16];
	ipcbus_recv_batch batch;
	unsigned hangups=0;
	for(;;){
		size_t count=0;
		int r=ipcbus_conn_recv_as(conn,NULL,0,ent,ARRAY_SIZE(ent),0,0,cred,&count,&batch);
		if(r==EAGAIN)return hangups;
		if(r)return UINT_MAX;
		for(size_t i=0;i<count;i++)if(ent[i].type==IPCBUS_MSG_HANGUP)hangups++;
		ipcbus_conn_recv_finish(&batch,false);
	}
}

static void test_property_acl_lifetime_case(const char*path,const char*name,bool evict){
	task*self=task_current();
	mm_struct*mm=NULL,*saved_mm=self?self->mm:NULL;
	const perm_cred*saved_override=self?self->perm_override:NULL;
	uint8_t saved_role=self?self->aux_role:0;
	char saved_unit[sizeof(self->aux_role_unit)];
	perm_cred watcher,owner_cred;
	ipcbus_conn*watch=NULL,*owner=NULL,*manager=NULL;
	ipcbus_sub*direct=NULL,*prefix=NULL;
	ipcbus_property*property=NULL;
	ipcbus_kproperty*kproperty=NULL;
	ipcbus_sender owner_sender={0};
	uint64_t generation=0;
	const void*data;
	size_t len;
	bool policy=false;
	int error=0,r;
	if(!check(self&&(mm=mm_new())!=NULL,"prepare property lifetime ACL credentials"))goto out;
	memcpy(saved_unit,self->aux_role_unit,sizeof(saved_unit));
	self->mm=mm;
	perm_cred_current(&watcher);
	watcher.uid=watcher.ruid=1001;
	watcher.gid=watcher.rgid=1001;
	watcher.ngroups=0;
	watcher.caps=watcher.permitted=0;
	watcher.service_grants=0;
	watcher.role=AUX_ROLE_NONE;
	watcher.role_unit[0]=0;
	watcher.invalid=0;
	watcher.bus=0;
	if(!check(!ipcbus_policy_set(path,watcher.uid,-1),"allow the ACL watcher to monitor the lifetime path"))goto out;
	policy=true;
	self->perm_override=&watcher;
	watch=ipcbus_conn_new(0,false,&error);
	if(!check(watch!=NULL,"create the ACL watcher connection"))goto out;
	watcher.bus=watch->id;
	if(!check(!ipcbus_sub_create(watch,NULL,IPCBUS_KIND_PROPERTY,path,name,1,&direct),
		"subscribe directly before the ACL property exists"))goto out;
	if(!check(!ipcbus_sub_create_prefix(watch,NULL,IPCBUS_SUB_NAMES,IPCBUS_KIND_PROPERTY,path,2,&prefix),
		"subscribe to names before the ACL property exists"))goto out;
	self->perm_override=NULL;
	data=value_int(1,&len);
	if(evict){
		if(!check(!ipcbus_kproperty_create_mode(path,name,0,0600,data,len,NULL,NULL,&kproperty),
			"create an unreadable kernel property for path eviction"))goto out;
		(void)acl_hangups(watch,&watcher);
		self->aux_role=AUX_ROLE_MANAGER;
		strlcpy(self->aux_role_unit,"ipcbus-acl",sizeof(self->aux_role_unit));
		manager=ipcbus_conn_new(0,true,&error);
		if(!check(manager!=NULL,"create the ACL path manager"))goto out;
		r=ipcbus_path_reserve(manager,path,"ipcbus-acl",&generation);
		check(!r&&acl_hangups(watch,&watcher)==0,
			"path eviction filters HANGUP for unread direct and prefix watchers");
		if(!r)check(!ipcbus_path_release(manager,path,"ipcbus-acl",generation),
			"release the ACL eviction path");
	}else{
		check(!ipcbus_policy_remove(path),"temporarily remove the watcher policy for the owner");
		policy=false;
		owner_cred=watcher;
		owner_cred.uid=owner_cred.ruid=2000;
		owner_cred.gid=owner_cred.rgid=2000;
		self->perm_override=&owner_cred;
		owner=ipcbus_conn_new(0,false,&error);
		if(!check(owner!=NULL,"create the persistent property owner connection"))goto out;
		data=value_int(2,&len);
		ipcbus_sender_current(&owner_sender,owner);
		{
			ipcbus_src src={.kptr=data,.len=len};
			ipcbus_pvalue*value=NULL;
			if(!check(!ipcbus_pvalue_new(&src,&owner_sender,&value),
				"make the persistent ACL property value"))goto out;
			if(value){
				r=ipcbus_property_create(owner,NULL,path,name,0,IPCBUS_PROP_PERSISTENT,
					0600,value,NULL,NULL,&property);
				value=NULL;
				check(!r,"create the unreadable persistent ACL property");
			}
		}
		self->perm_override=NULL;
		if(property)ipcbus_property_release(property),property=NULL;
		if(owner){ipcbus_conn_shutdown(owner);ipcbus_conn_put(owner);owner=NULL;}
		check(!ipcbus_policy_set(path,watcher.uid,-1),"restore the watcher policy for orphan reclaim");
		policy=true;
		(void)acl_hangups(watch,&watcher);
		data=value_int(3,&len);
		check(!ipcbus_kproperty_create_mode(path,name,0,0600,data,len,NULL,NULL,&kproperty),
			"reclaim the unreadable orphan property in the kernel");
		check(acl_hangups(watch,&watcher)==0,
			"orphan reclaim filters HANGUP for unread direct and prefix watchers");
	}
out:
	if(owner){ipcbus_conn_shutdown(owner);ipcbus_conn_put(owner);}
	if(manager){ipcbus_conn_shutdown(manager);ipcbus_conn_put(manager);}
	if(kproperty)ipcbus_kproperty_destroy(kproperty);
	if(property)ipcbus_property_destroy(property);
	if(prefix)ipcbus_sub_destroy(prefix);
	if(direct)ipcbus_sub_destroy(direct);
	if(watch){ipcbus_conn_shutdown(watch);ipcbus_conn_put(watch);}
	if(policy)ipcbus_policy_remove(path);
	self->perm_override=(perm_cred*)saved_override;
	self->aux_role=saved_role;
	memcpy(self->aux_role_unit,saved_unit,sizeof(saved_unit));
	self->mm=saved_mm;
	if(mm)mm_unref(mm);
}

static void test_property_acl_lifetime(void){
	test_property_acl_lifetime_case("/ktest/ipcbus-acl-evict","Value",true);
	test_property_acl_lifetime_case("/ktest/ipcbus-acl-reclaim","Value",false);
}
static int orphan_create(ipcbus_kconn *conn, const char *name, uint32_t flags,
			 ipcbus_property **out)
{
	ipcbus_sender who = { 0 };
	ipcbus_pvalue *value;
	size_t length;
	ipcbus_src src = { 0 };
	int r;

	src.kptr = value_int(7, &length);
	src.len = length;
	r = ipcbus_pvalue_new(&src, &who, &value);
	if (r)
		return r;
	return ipcbus_property_create(conn, NULL, PATH "/cap-orphans", name, 0,
				      flags,
				      IPCBUS_MODE_DEFAULT, value, NULL, NULL,
				      out);
}

static void test_orphan_capabilities(void)
{
	ipcbus_kconn *conn = NULL;
	task *self = task_current();
	uid_t saved_uid;
	uint64_t saved_caps;

	if (!check(self && !ipcbus_kconn_create(0, &conn),
		   "prepare orphan capability checks"))
		return;
	saved_uid = self->euid;
	saved_caps = self->cap_effective;
	for (unsigned int index = 0; index < 5; index++) {
		char name[16];
		ipcbus_property *prop = NULL;
		ipcbus_kproperty *cleanup = NULL;
		const void *data;
		size_t length;
		int r;

		snprintf(name, sizeof(name), "cap%u", index);
		self->euid = 4321;
		self->cap_effective = 0;
		r = orphan_create(conn, name,
			IPCBUS_PROP_PERSISTENT|IPCBUS_PROP_CAP(NS_CAP_FOWNER), &prop);
		if (!check(!r,
			   "create a persistent property owned by another uid"))
			continue;
		ipcbus_property_release(prop);
		self->euid = index == 0 ? 0 : index < 3 ? 1234 : 4321;
		self->cap_effective = index == 0 ? 1ULL << NS_CAP_FOWNER :
				      index == 1 ? 1ULL << NS_CAP_IPC_OWNER :
				      index == 2 ? (1ULL << NS_CAP_SYS_ADMIN) |
						   (1ULL << NS_CAP_FOWNER) :
				      index == 3 ? 0 : 1ULL << NS_CAP_FOWNER;
		prop = NULL;
		r = orphan_create(conn, name, IPCBUS_PROP_PERSISTENT, &prop);
		if (index == 0)
			check(r == EACCES,
			      "CAP_FOWNER cannot take over an IPC property");
		else if (index == 1)
			check(r == EACCES,
			      "CAP_IPC_OWNER cannot take over an IPC property");
		else if (index == 2)
			check(!r,
			      "non-root CAP_SYS_ADMIN can take over an IPC property");
		else if (index == 3)
			check(r == EACCES,
			      "the owner still needs the old property capability");
		else
			check(!r, "the owner can take over its IPC property");
		if (!r)
			ipcbus_property_release(prop);
		data = value_int(0, &length);
		if (!ipcbus_kproperty_create(PATH "/cap-orphans", name, 0, data,
					     length, NULL, NULL, &cleanup))
			ipcbus_kproperty_destroy(cleanup);
	}
	self->euid = saved_uid;
	self->cap_effective = saved_caps;
	ipcbus_kconn_destroy(conn);
}

static void test_default_capability_properties(void)
{
	ipcbus_kproperty *prop = NULL;
	const void *data;
	size_t len;
	int r;

	data = value_int(1, &len);
	r = ipcbus_kproperty_create(PATH "/cap-defaults", "Value", 0, data,
				    len, NULL, NULL, &prop);
	check(!r && prop,
	      "a property without a capability claim can be created");
	if (prop)
		ipcbus_kproperty_destroy(prop);
	data = value_int(2, &len);
	r = ipcbus_kproperty_create(PATH "/cap-defaults", "Claim",
		IPCBUS_PROP_CAP(NS_CAP_FOWNER), data, len, NULL, NULL, &prop);
	check(!r && prop, "a capability-claimed property can be created");
	if (prop) {
		check(!ipcbus_kproperty_set(prop, data, len),
			"the property owner can update its claimed property");
		ipcbus_kproperty_destroy(prop);
	}
}

static void test_invalid_capabilities(void){
	ipcbus_kmethod*m=NULL;
	ipcbus_kproperty*p=NULL;
	const void*data;
	size_t len;
	data=value_int(0,&len);
	check(ipcbus_kmethod_create_ex(PATH,"BadCap",
		IPCBUS_REG_CAP(NS_CAP_LAST+1),echo,NULL,&m)==EINVAL&&!
		m,"a method rejects an out-of-range capability claim");
	if(m)ipcbus_kmethod_destroy(m);
	check(ipcbus_kproperty_create(PATH,"BadCap",IPCBUS_PROP_CAP(63),data,
		len,NULL,NULL,&p)==EINVAL&&!p,
		"a property rejects an out-of-range capability claim");
	if(p)ipcbus_kproperty_destroy(p);
	check(!ipcbus_kcall_capable(NULL,NS_CAP_LAST),
		"a capability query without a caller is denied");
	check(!ipcbus_kcall_capable(NULL,NS_CAP_LAST+1),
		"an out-of-range kernel capability query is denied");
}

static bool property_int_is(ipcbus_property*prop,int64_t expected){
	int64_t value;
	bool good;
	spinlock_lock(&prop->entry->lock);
	good=ipcbus_view_int(ipcbus_view_root(prop->value->data,
		prop->value->len,NULL),&value)&&value==expected;
	spinlock_unlock(&prop->entry->lock);
	return good;
}

static void test_property_batch_capability(void){
	ipcbus_kproperty*first=NULL,*second=NULL;
	ipcbus_property*props[2];
	ipcbus_pvalue*values[2]={0};
	ipcbus_sender who={0};
	perm_cred cred={.uid=0,.gid=0};
	ipcbus_src src;
	const void*data;
	size_t len;
	int r;
	data=value_int(0,&len);
	if(!check(!ipcbus_kproperty_create(PATH,"BatchAllowed",0,data,len,
		NULL,NULL,&first)&&!ipcbus_kproperty_create(PATH,"BatchDenied",
		IPCBUS_PROP_CAP(NS_CAP_FOWNER),data,len,NULL,NULL,&second),
		"create mixed-capability batch properties"))goto out;
	props[0]=first;props[1]=second;
	data=value_int(1,&len);
	src=(ipcbus_src){.kptr=data,.len=len};
	if(!check(!ipcbus_pvalue_new(&src,&who,&values[0]),
		"make the allowed batch value"))goto out;
	data=value_int(2,&len);
	src=(ipcbus_src){.kptr=data,.len=len};
	if(!check(!ipcbus_pvalue_new(&src,&who,&values[1]),
		"make the denied batch value"))goto out;
	r=ipcbus_property_write_many(props,values,2,true,&cred);
	values[0]=values[1]=NULL;
	check(r==EACCES,"a mixed-capability batch is denied atomically");
	check(property_int_is(first,0)&&property_int_is(second,0),
		"a denied batch writes neither property");
out:
	if(values[0])ipcbus_pvalue_put(values[0]);
	if(values[1])ipcbus_pvalue_put(values[1]);
	if(first)ipcbus_kproperty_destroy(first);
	if(second)ipcbus_kproperty_destroy(second);
}

static void test_live_credentials(void)
{
	task *self = task_current();
	mm_struct *test_mm, *saved_mm = self ? self->mm : NULL;
	uid_t saved_uid, saved_euid;
	gid_t saved_gid, saved_egid;
	uint64_t saved_caps;
	ipcbus_channel *channel = NULL;
	ipcbus_sub *sub = NULL;
	ipcbus_conn *receiver = NULL, *server = NULL, *caller = NULL;
	ipcbus_method *method = NULL;
	ipcbus_pending *pending = NULL;
	ipcbus_msg msg = { 0 };
	struct ipcbus_recv_ent ents[4];
	ipcbus_recv_batch batch;
	const void *data;
	size_t len, n = 0;
	int error, r;

	if (!check(self, "prepare live IPCBUS credential checks"))
		return;
	test_mm = mm_new();
	if (!check(test_mm, "make a userspace address space for live credentials"))
		return;
	self->mm = test_mm;
	saved_uid = self->uid;
	saved_euid = self->euid;
	saved_gid = self->gid;
	saved_egid = self->egid;
	saved_caps = self->cap_effective;
	self->uid = self->euid = 0;
	self->gid = self->egid = 0;
	self->cap_effective = NS_CAP_FULL;

	r = ipcbus_channel_create(NULL, PATH "/live", "Events", 0600, &channel);
	check(!r, "create a private channel for live subscription checks");
	if (!r)
		receiver = ipcbus_conn_new(0, false, &error);
	if (receiver)
		r = ipcbus_sub_create(receiver, NULL, IPCBUS_KIND_CHANNEL,
			PATH "/live", "Events", 1, &sub);
	check(!r && sub, "subscribe before changing credentials");
	if (!r) {
		data = value_int(1, &len);
		msg = (ipcbus_msg){
			.type = IPCBUS_MSG_EVENT,
			.data = { .kptr = data, .len = len },
		};
		r = ipcbus_channel_send(channel, &msg);
	}
	self->uid = self->euid = 1001;
	self->gid = self->egid = 1001;
	self->cap_effective = 0;
	if (receiver && !r) {
		r = ipcbus_conn_recv(receiver, NULL, 0, ents, ARRAY_SIZE(ents),
			0, 0, &n, &batch);
		check(!r && !n, "a queued subscription is revoked after setuid");
		if (!r)
			ipcbus_conn_recv_finish(&batch, false);
	}
	if (sub)
		ipcbus_sub_destroy(sub);
	if (receiver) {
		ipcbus_conn_shutdown(receiver);
		ipcbus_conn_put(receiver);
	}
	if (channel)
		ipcbus_channel_destroy(channel);

	self->uid = self->euid = 0;
	self->gid = self->egid = 0;
	self->cap_effective = NS_CAP_FULL;
	server = ipcbus_conn_new(0, false, &error);
	caller = ipcbus_conn_new(0, false, &error);
	if (server && caller)
		r = ipcbus_method_create(server, NULL, "/ipcbus/live-credential", "Call", 2, 0,
			0700, 0, NULL, NULL, &method);
	if (method)
		pending = ipcbus_pending_new(caller, method, false);
	if (pending) {
		ipcbus_sender_current(&msg.who, caller);
		r = ipcbus_call_start(pending, &msg);
		check(!r, "queue a method call before changing credentials");
	}
	self->uid = self->euid = 1001;
	self->gid = self->egid = 1001;
	self->cap_effective = 0;
	if (server && pending && !r) {
		n = 0;
		r = ipcbus_conn_recv(server, NULL, 0, ents, ARRAY_SIZE(ents),
			0, 0, &n, &batch);
		check(!r && !n, "a queued method call is revoked after setuid");
		if (!r)
			ipcbus_conn_recv_finish(&batch, false);
		check(ipcbus_call_wait(pending, 0) == EACCES,
			"revoking a queued call reports access denied");
	}
	self->uid = saved_uid;
	self->euid = saved_euid;
	self->gid = saved_gid;
	self->egid = saved_egid;
	self->cap_effective = saved_caps;
	if (pending)
		ipcbus_pending_put(pending);
	if (method)
		ipcbus_method_destroy(method);
	if (caller) {
		ipcbus_conn_shutdown(caller);
		ipcbus_conn_put(caller);
	}
	if (server) {
		ipcbus_conn_shutdown(server);
		ipcbus_conn_put(server);
	}
	self->mm = saved_mm;
	mm_unref(test_mm);
}

static void test_recv_shutdown_refs(void){
	ipcbus_channel*channel=NULL;
	ipcbus_sub*sub=NULL;
	ipcbus_conn*receiver=NULL;
	ipcbus_msg msg={0};
	struct ipcbus_recv_ent ent[1];
	ipcbus_recv_batch batch={0};
	const void*data;
	size_t len=0,n=0;
	unsigned subs=__atomic_load_n(&ipcbus_alive_subs,__ATOMIC_RELAXED);
	int error=0,r;
	data=value_int(1,&len);
	r=ipcbus_channel_create(NULL,PATH "/recv-shutdown","Events",0600,&channel);
	if(!r)receiver=ipcbus_conn_new(0,false,&error);
	if(receiver)r=ipcbus_sub_create(receiver,NULL,IPCBUS_KIND_CHANNEL,
		PATH "/recv-shutdown","Events",1,&sub);
	if(!r)msg=(ipcbus_msg){.type=IPCBUS_MSG_EVENT,
		.data={.kptr=data,.len=len}};
	if(!r)r=ipcbus_channel_send(channel,&msg);
	if(!r)r=ipcbus_conn_recv(receiver,NULL,0,ent,1,0,0,&n,&batch);
	check(!r&&n==1,"receive a descriptor before connection shutdown");
	if(!r)ipcbus_conn_recv_finish(&batch,true);
	if(!r)ipcbus_conn_shutdown(receiver);
	if(receiver){
		ipcbus_conn_shutdown(receiver);
		ipcbus_conn_put(receiver);
		receiver=NULL;
	}
	if(sub)ipcbus_sub_destroy(sub);
	if(channel)ipcbus_channel_destroy(channel);
	check(__atomic_load_n(&ipcbus_alive_subs,__ATOMIC_RELAXED)==subs,
		"shutdown releases references from an in-flight receive batch");
}

static void test_queued_credential_drop(void)
{
	task *self = task_current();
	uint64_t saved_caps;
	ipcbus_conn *server = NULL, *caller = NULL;
	ipcbus_method *method = NULL;
	ipcbus_pending *pending = NULL;
	ipcbus_msg msg = { 0 };
	struct ipcbus_recv_ent ent[1];
	ipcbus_recv_batch batch = { 0 };
	size_t n = 0;
	unsigned calls_before;
	mm_struct *saved_mm, *test_mm;
	bool leak_good = true;
	int error = 0, r;

	if (!check(self, "prepare queued credential revocation"))
		return;
	/* Only a caller with an address space has live credentials to check. */
	test_mm = mm_new();
	if (!check(test_mm, "make a userspace address space for the caller"))
		return;
	saved_mm = self->mm;
	self->mm = test_mm;
	saved_caps = self->cap_effective;
	self->cap_effective = NS_CAP_FULL;
	server = ipcbus_conn_new(0, false, &error);
	if (!check(server, "create the queued capability method owner"))
		goto out;
	r = ipcbus_method_create(server, NULL, "/ipcbus/queued-credential", "QueuedCap", 2,
		IPCBUS_REG_CAP(NS_CAP_FOWNER), 0777, 0, NULL, NULL,
		&method);
	if (!check(!r, "create the capability-gated queued method"))
		goto out;
	caller = ipcbus_conn_new(0, false, &error);
	if (!check(caller, "create a caller with its original capability ceiling"))
		goto out;
	pending = ipcbus_pending_new(caller, method, false);
	if (!check(pending, "create the queued capability request"))
		goto out;
	ipcbus_sender_current(&msg.who, caller);
	r = ipcbus_call_start(pending, &msg);
	if (!check(!r, "queue a method call before dropping a capability"))
		goto out;
	self->cap_effective &= ~(UINT64_C(1) << NS_CAP_FOWNER);
	r = ipcbus_conn_recv(server, NULL, 0, ent, ARRAY_SIZE(ent), 0, 0,
		&n, &batch);
	check(!r && !n,
		"queued dispatch withholds the handler after a capability is dropped");
	if (!r) {
		ipcbus_conn_recv_finish(&batch, true);
		check(ipcbus_call_wait(pending, 0) == EACCES,
			"the revoked queued request completes with access denied");
	}
	ipcbus_pending_put(pending);
	pending = NULL;
	self->cap_effective = NS_CAP_FULL;
	if (server && caller && method) {
		ipcbus_msg oneway = { 0 };
		perm_cred oneway_cred;
		perm_cred_current(&oneway_cred);
		oneway_cred.bus = caller->id;
		ipcbus_sender_current(&oneway.who, caller);
		r = ipcbus_call_oneway(method, &oneway, &oneway_cred);
		check(!r, "queue a one-way call before dropping a capability");
		self->cap_effective &= ~(UINT64_C(1) << NS_CAP_FOWNER);
		n = 0;
		r = ipcbus_conn_recv(server, NULL, 0, ent, ARRAY_SIZE(ent),
			0, 0, &n, &batch);
		check(!r && !n, "a revoked one-way call never reaches its handler");
		if (!r)
			ipcbus_conn_recv_finish(&batch, false);
		self->cap_effective = NS_CAP_FULL;
		calls_before = ipcbus_alive_calls;
		for (unsigned int attempt = 0; attempt < 8; attempt++) {
			pending = ipcbus_pending_new(caller, method, false);
			if (!pending) {
				leak_good = false;
				break;
			}
			ipcbus_sender_current(&msg.who, caller);
			r = ipcbus_call_start(pending, &msg);
			if (!r) {
				self->cap_effective &= ~(UINT64_C(1) << NS_CAP_FOWNER);
				n = 0;
				r = ipcbus_conn_recv(server, NULL, 0, ent,
					ARRAY_SIZE(ent), 0, 0, &n, &batch);
				if (!r)
					ipcbus_conn_recv_finish(&batch, false);
				leak_good = leak_good && !r && !n &&
					ipcbus_call_wait(pending, 0) == EACCES;
			}
			else
				leak_good = false;
			ipcbus_pending_put(pending);
			pending = NULL;
			self->cap_effective = NS_CAP_FULL;
		}
		check(leak_good && ipcbus_alive_calls == calls_before,
			"repeated revoked calls release every pending reference");
	}

out:
	self->cap_effective = saved_caps;
	if (server)
		ipcbus_conn_shutdown(server);
	if (pending)
		ipcbus_pending_put(pending);
	if (method)
		ipcbus_method_destroy(method);
	if (caller) {
		ipcbus_conn_shutdown(caller);
		ipcbus_conn_put(caller);
	}
	if (server)
		ipcbus_conn_put(server);
	self->mm = saved_mm;
	mm_unref(test_mm);
}

#ifdef CONFIG_FULL_SELFTEST
#define SNAP_GROUP 4321U

static void snap_set_group(task*t,bool member){
	sched_lock_acquire();
	t->ngroups=member?1:0;
	t->groups[0]=member?SNAP_GROUP:0;
	sched_lock_release();
}

// the snapshots of what waits in conn's queue, each held for the caller: how many there were
static size_t snap_queued(ipcbus_conn*conn,const ipcbus_snap**out,size_t cap){
	size_t n=0;
	spinlock_lock(&conn->lock);
	for(list*l=conn->queue.head;l&&n<cap;l=list_next(l)){
		ipcbus_qnode*q=container_of(l,ipcbus_qnode,node);
		if(q->kind==IPCBUS_Q_DESC)out[n++]=ipcbus_snap_get(container_of(q,ipcbus_desc,q)->snap);
	}
	spinlock_unlock(&conn->lock);
	return n;
}

static bool snap_pool_empty(ipcbus_conn*conn){
	bool empty;
	spinlock_lock(&conn->lock);
	empty=!conn->pool.used&&!conn->pool.dused&&list_queue_empty(&conn->queue);
	spinlock_unlock(&conn->lock);
	return empty;
}

/*
 * What a queued message says of who it is for, or who sent it, is kept
 * apart from it: shared, never changed, given back with the last message,
 * and with no memory for it nothing is queued in its place.
 */
static void test_queued_snapshots(void){
	const char*path=PATH "/snapshot";
	task*self=task_current();
	mm_struct*mm=NULL,*saved_mm;
	uint32_t saved_ngroups;
	gid_t saved_group;
	ipcbus_conn*server=NULL,*caller=NULL,*trusted=NULL;
	ipcbus_channel*channel=NULL;
	ipcbus_method*method=NULL;
	ipcbus_sub*sub[2]={NULL,NULL},*kernel_sub=NULL;
	const ipcbus_snap*snap[4]={NULL,NULL,NULL,NULL};
	ipcbus_msg event={.type=IPCBUS_MSG_EVENT},call={0};
	struct ipcbus_recv_ent ent[8];
	ipcbus_recv_batch batch={0};
	perm_cred cred,before;
	size_t n=0,held=0,lost=0;
	int error=0,r;
	if(!check(self&&(mm=mm_new()),"prepare queued credential snapshots"))return;
	saved_mm=self->mm;
	saved_ngroups=self->ngroups;
	saved_group=self->groups[0];
	self->mm=mm;
	snap_set_group(self,true);
	event.data.kptr=value_int(1,&event.data.len);
	r=ipcbus_channel_create(NULL,path,"Events",0444,&channel);
	if(!r)server=ipcbus_conn_new(0,false,&error);
	if(server)caller=ipcbus_conn_new(0,false,&error);
	if(caller)trusted=ipcbus_conn_new(0,true,&error);
	if(!check(!r&&server&&caller&&trusted,"make a server and a caller in a supplementary group"))goto out;
	for(size_t i=0;i<ARRAY_SIZE(sub)&&!r;i++)
		r=ipcbus_sub_create(server,NULL,IPCBUS_KIND_CHANNEL,path,"Events",i+1,&sub[i]);
	if(!r)r=ipcbus_sub_create(trusted,NULL,IPCBUS_KIND_CHANNEL,path,"Events",4,&kernel_sub);
	if(!r)r=ipcbus_method_create(server,NULL,"/ipcbus/snapshot","Call",3,0,0777,0,NULL,NULL,&method);
	if(!check(!r,"subscribe the server twice and give it a method"))goto out;
	// what is queued so far says that the channel is there
	r=ipcbus_conn_recv(server,NULL,0,ent,ARRAY_SIZE(ent),0,0,&n,&batch);
	if(!r)ipcbus_conn_recv_finish(&batch,false);
	if(!r)r=ipcbus_kconn_recv(trusted,NULL,0,ent,ARRAY_SIZE(ent),0,&n);
	if(!check(!r&&snap_pool_empty(server)&&snap_pool_empty(trusted),"start with nothing queued"))goto out;

	__atomic_store_n(&ipcbus_snap_test_fail,self,__ATOMIC_RELAXED);
	perm_cred_current(&cred);
	cred.bus=caller->id;
	ipcbus_sender_current(&call.who,caller);
	r=ipcbus_call_oneway(method,&call,&cred);
	check(r==ENOMEM&&snap_pool_empty(server),
		"a one way call with no memory for its caller fails and queues nothing");
	r=ipcbus_channel_send(channel,&event);
	__atomic_store_n(&ipcbus_snap_test_fail,NULL,__ATOMIC_RELAXED);
	n=0;
	if(!r&&!(r=ipcbus_conn_recv(server,NULL,0,ent,ARRAY_SIZE(ent),0,0,&n,&batch)))
		ipcbus_conn_recv_finish(&batch,false);
	for(size_t i=0;i<n;i++)if(ent[i].type==IPCBUS_MSG_LOST)lost++;
	check(!r&&n==2&&lost==2&&!sub[0]->queued&&!sub[1]->queued&&snap_pool_empty(server),
		"an event with no memory for its subscribers is lost to each and queues nothing");
	n=0;
	r=ipcbus_kconn_recv(trusted,NULL,0,ent,ARRAY_SIZE(ent),0,&n);
	check(!r&&n==1&&ent[0].type==IPCBUS_MSG_EVENT&&!trusted->snap,
		"a kernel subscriber needs no snapshot and still gets the event");
	if(!r)release_all(trusted,ent,n);
	ipcbus_sub_destroy(kernel_sub);
	kernel_sub=NULL;

	r=ipcbus_channel_send(channel,&event);
	if(!r)r=ipcbus_channel_send(channel,&event);
	held=snap_queued(server,snap,ARRAY_SIZE(snap));
	// the four messages, the connection and the four held here
	if(!check(!r&&held==4&&snap[0]&&snap[1]==snap[0]&&snap[2]==snap[0]&&snap[3]==snap[0]&&
		__atomic_load_n(&snap[0]->refs,__ATOMIC_RELAXED)==9,
		"messages queued for one identity share a snapshot of it"))goto out;
	memcpy(&before,&snap[0]->cred,sizeof(before));
	snap_set_group(self,false);
	r=ipcbus_conn_recv(server,NULL,0,ent,ARRAY_SIZE(ent),0,0,&n,&batch);
	check(!r&&!n&&snap_pool_empty(server),
		"events queued for a group member are dropped once the reader left the group");
	if(!r)ipcbus_conn_recv_finish(&batch,false);
	r=ipcbus_channel_send(channel,&event);
	check(!r&&!memcmp(&before,&snap[0]->cred,sizeof(before))&&
		perm_cred_in_group(&snap[0]->cred,SNAP_GROUP)&&
		__atomic_load_n(&snap[0]->refs,__ATOMIC_RELAXED)==4,
		"a queued snapshot stays as it was and every dropped message gave it back once");
	n=0;
	r=ipcbus_conn_recv(server,NULL,0,ent,ARRAY_SIZE(ent),0,0,&n,&batch);
	check(!r&&n==2,"events queued for the changed identity reach it");
	if(!r)ipcbus_conn_recv_finish(&batch,false);
	while(held)ipcbus_snap_put(snap[--held]);

	snap_set_group(self,true);
	perm_cred_current(&cred);
	cred.bus=caller->id;
	r=ipcbus_call_oneway(method,&call,&cred);
	held=snap_queued(server,snap,ARRAY_SIZE(snap));
	if(!check(!r&&held==1&&snap[0]&&snap[0]->pid==self->pid&&
		perm_cred_in_group(&snap[0]->cred,SNAP_GROUP),
		"a queued one way call keeps its caller with its groups"))goto out;
	snap_set_group(self,false);
	n=0;
	r=ipcbus_conn_recv(server,NULL,0,ent,ARRAY_SIZE(ent),0,0,&n,&batch);
	check(!r&&!n&&snap_pool_empty(server)&&__atomic_load_n(&snap[0]->refs,__ATOMIC_RELAXED)==1,
		"a one way call is dropped once its caller left the group, and its snapshot with it");
	if(!r)ipcbus_conn_recv_finish(&batch,false);
out:
	__atomic_store_n(&ipcbus_snap_test_fail,NULL,__ATOMIC_RELAXED);
	while(held)ipcbus_snap_put(snap[--held]);
	ipcbus_sender_put(&call.who);
	for(size_t i=0;i<ARRAY_SIZE(sub);i++)if(sub[i])ipcbus_sub_destroy(sub[i]);
	if(kernel_sub)ipcbus_sub_destroy(kernel_sub);
	if(server)ipcbus_conn_shutdown(server);
	if(method)ipcbus_method_destroy(method);
	if(channel)ipcbus_channel_destroy(channel);
	if(trusted){ipcbus_conn_shutdown(trusted);ipcbus_conn_put(trusted);}
	if(caller){ipcbus_conn_shutdown(caller);ipcbus_conn_put(caller);}
	if(server)ipcbus_conn_put(server);
	sched_lock_acquire();
	self->ngroups=saved_ngroups;
	self->groups[0]=saved_group;
	sched_lock_release();
	self->mm=saved_mm;
	mm_unref(mm);
}
#endif

static void test_property(void){
	unsigned properties=ipcbus_alive_properties,values=ipcbus_alive_values;
	ipcbus_kproperty*p=NULL,*q=NULL;
	struct ipcbus_recv_ent e[8];
	ipcbus_kconn*c=NULL;
	ipcbus_ksub*w=NULL;
	uint64_t buf[4],v0=0,v1=0,v2=0,v3=0;
	uint8_t*big;
	const void*data;
	size_t len=0,n=0;
	int32_t status=0;
	int r;
	data=value_int(1,&len);
	if(!check(!ipcbus_kproperty_create(PATH,"Prop",0,data,len,NULL,NULL,&p),"create a property"))return;
	check(ipcbus_kproperty_create(PATH,"Prop",0,data,len,NULL,NULL,&q)==EEXIST,"a second property of one name is refused");
	check(ipcbus_kproperty_create(PATH,"Kept",IPCBUS_PROP_PERSISTENT,data,len,NULL,NULL,&q)==EINVAL,
		"a kernel property never outlives its owner, it is the kernel");
	check(prop_is(1),"anyone reads its value");
	check(ipcbus_kproperty_get(PATH,"Prop",buf,0,&len,NULL)==EMSGSIZE&&len==8,"a short buffer gets EMSGSIZE and the size needed");
	if(!check(!ipcbus_kconn_create(0,&c),"create a connection to watch with"))goto out;
	check(!ipcbus_kconn_watch(c,PATH,"Prop",5,&w),"watch the property");
	r=ipcbus_kconn_recv(c,NULL,0,e,8,0,&n);
	check(!r&&n==2&&e[0].type==IPCBUS_MSG_UP&&e[1].cookie==5&&changed_is(c,&e[1],1,&v0),
		"a watcher hears the property is up, and its value");
	release_all(c,e,n);
	data=value_int(2,&len);
	check(!ipcbus_kproperty_set(p,data,len),"the owner writes");
	data=value_int(4,&len);
	check(!ipcbus_kproperty_write(PATH,"Prop",data,len,0,&status),"anyone writes one open to all");
	r=ipcbus_kconn_recv(c,NULL,0,e,8,0,&n);
	check(!r&&n==2&&changed_is(c,&e[0],2,&v1)&&changed_is(c,&e[1],4,&v2)&&v0<v1&&v1<v2,
		"a watcher gets every new value, versions going up");
	release_all(c,e,n);
	check(!ipcbus_kproperty_set_flags(p,IPCBUS_PROP_READONLY),"make it read only");
	data=value_int(6,&len);
	check(ipcbus_kproperty_write(PATH,"Prop",data,len,0,&status)==EACCES&&prop_is(4),"nobody else writes one read only");
	check(!ipcbus_kproperty_set(p,data,len)&&prop_is(6),"its owner still does");
	check(ipcbus_kproperty_set_flags(p,IPCBUS_PROP_REVIEW)==EINVAL,"a kernel property reviews only with a handler");
	check(ipcbus_kproperty_set(p,"not a value",11)==EINVAL,"a value has to be well formed");
	ipcbus_writer_reset(&tw);
	ipcbus_write_fd(&tw,0);
	data=finish(&len);
	check(data&&ipcbus_kproperty_set(p,data,len)==EINVAL,"a value carries no descriptor");
	if((big=zalloc(IPCBUS_PROPERTY_MAX))){
		data=value_blob(big,IPCBUS_PROPERTY_MAX,&len);
		check(ipcbus_kproperty_set(p,data,len)==EMSGSIZE&&prop_is(6),"a value past IPCBUS_PROPERTY_MAX is refused");
		free(big);
	}
	ipcbus_kproperty_destroy(p);
	p=NULL;
	r=ipcbus_kconn_recv(c,NULL,0,e,8,0,&n);
	check(!r&&n==2&&changed_is(c,&e[0],6,&v3)&&v3>v2&&e[1].type==IPCBUS_MSG_HANGUP,"a watcher hears the last value, then the property go");
	release_all(c,e,n);
	check(ipcbus_kproperty_get(PATH,"Prop",buf,sizeof(buf),&len,NULL)==ENOENT,"a destroyed property is gone");
	data=value_int(0,&len);
	reviews=0;
	if(check(!ipcbus_kproperty_create(PATH,"Prop",IPCBUS_PROP_REVIEW,data,len,review_even,NULL,&p),"create a reviewed property")){
		r=ipcbus_kconn_recv(c,NULL,0,e,8,0,&n);
		check(!r&&n==2&&e[0].type==IPCBUS_MSG_UP&&changed_is(c,&e[1],0,&v0)&&v0>v3,
			"a watcher hears it come back, its versions still going up");
		release_all(c,e,n);
		data=value_int(8,&len);
		check(!ipcbus_kproperty_write(PATH,"Prop",data,len,0,&status)&&!status&&prop_is(8),"a write its owner takes takes effect");
		data=value_int(9,&len);
		check(ipcbus_kproperty_write(PATH,"Prop",data,len,0,&status)==EPERM&&status==-EPERM&&prop_is(8),
			"a write its owner refuses fails with the owner's errno");
		data=value_int(-1,&len);
		check(!ipcbus_kproperty_write(PATH,"Prop",data,len,0,&status)&&status==1&&prop_is(100),
			"its owner may write something else instead");
		check(reviews==3,"every write by someone else was reviewed");
		// the review wrote its own value through the same writer
		data=value_int(-1,&len);
		check(!ipcbus_kproperty_set(p,data,len)&&prop_is(-1)&&reviews==3,"the owner's own write is not");
	}
	out:
	if(w)ipcbus_ksub_destroy(w);
	if(c)ipcbus_kconn_destroy(c);
	if(p)ipcbus_kproperty_destroy(p);
	check(ipcbus_alive_properties==properties&&ipcbus_alive_values==values,"every property and value is freed");
}

static void test_review_live_writes(void){
	task *self=task_current();
	ipcbus_conn *server=NULL,*caller=NULL;
	ipcbus_property *live=NULL,*batch=NULL;
	ipcbus_pending *pending=NULL;
	ipcbus_pvalue *value=NULL,*batch_value=NULL;
	struct ipcbus_recv_ent ent[1];
	ipcbus_recv_batch recv={0};
	ipcbus_msg msg={0};
	ipcbus_src src={0};
	ipcbus_sender who={0};
	perm_cred cred,caller_cred,revoked_cred;
	mm_struct *test_mm=NULL,*saved_mm=self?self->mm:NULL;
	uint64_t version=0;
	const void *data;
	size_t len,n=0;
	int32_t status=0;
	int r;
	bool received=false,forgot=false,same;
	int64_t got=0;

	if(!check(self && (test_mm=mm_new())!=NULL,
		"prepare reviewed live-write checks"))goto out;
	self->mm=test_mm;
	if(!check((server=ipcbus_conn_new(0,false,&r))!=NULL,
		"create the reviewed owner connection"))goto out;
	perm_cred_current(&cred);
	caller_cred=cred;
	caller_cred.caps=UINT64_C(1)<<NS_CAP_FOWNER;
	revoked_cred=caller_cred;
	revoked_cred.caps=0;
	data=value_int(0,&len);
	src=(ipcbus_src){.kptr=data,.len=len};
	if(!check(!ipcbus_pvalue_new(&src,&who,&value),
		"make the reviewed live-write value"))goto out;
	r=ipcbus_property_create(server,NULL,"/ktest/review-live","Value",1,
		IPCBUS_PROP_REVIEW|IPCBUS_PROP_CAP(NS_CAP_FOWNER),0600,value,
		NULL,NULL,&live);
	value=NULL;
	if(!check(!r,"create a capability-gated reviewed property"))goto out;
	self->perm_override=&caller_cred;
	if(!check((caller=ipcbus_conn_new(0,false,&r))!=NULL,
		"create the reviewed caller connection"))goto out;
	pending=ipcbus_pending_new(caller,live->review,false);
	if(!check(pending!=NULL,"queue the reviewed caller"))goto out;
	data=value_int(8,&len);
	src=(ipcbus_src){.kptr=data,.len=len};
	msg=(ipcbus_msg){.about=live->entry,.data=src};
	ipcbus_sender_current(&msg.who,caller);
	r=ipcbus_call_start(pending,&msg);
	self->perm_override=NULL;
	if(!check(!r,"start the reviewed caller request"))goto out;
	r=ipcbus_conn_recv(server,NULL,0,ent,ARRAY_SIZE(ent),0,0,&n,&recv);
	received=!r&&n==1&&ent[0].type==IPCBUS_MSG_SET;
	check(received,"dispatch the reviewed request before its caller is revoked");
	if(!received)goto out;
	data=value_int(9,&len);
	src=(ipcbus_src){.kptr=data,.len=len};
	if(!check(!ipcbus_pvalue_new(&src,&who,&value),
		"make the owner review value"))goto out;
	self->perm_override=&revoked_cred;
	r=ipcbus_property_write(live,value,true,&revoked_cred,NULL,0,&status,&version);
	self->perm_override=NULL;
	value=NULL;
	spinlock_lock(&live->entry->lock);
	same=ipcbus_view_int(ipcbus_view_root(live->value->data,
		live->value->len,NULL),&got)&&got==0;
	spinlock_unlock(&live->entry->lock);
	check(r==EACCES&&same,
		"a reviewed owner write rejects a revoked caller credential");
	data=value_int(0,&len);
	src=(ipcbus_src){.kptr=data,.len=len};
	if(!check(!ipcbus_pvalue_new(&src,&who,&value),
		"make the reviewed batch property"))goto out;
	r=ipcbus_property_create(server,NULL,"/ktest/review-batch","Value",2,
		IPCBUS_PROP_REVIEW|IPCBUS_PROP_READONLY,0600,value,NULL,NULL,&batch);
	value=NULL;
	if(!check(!r,"create a read-only reviewed property"))goto out;
	data=value_int(1,&len);
	src=(ipcbus_src){.kptr=data,.len=len};
	if(!check(!ipcbus_pvalue_new(&src,&who,&batch_value),
		"make the reviewed batch value"))goto out;
	{
		ipcbus_property *props[1]={batch};
		ipcbus_pvalue *values[1]={batch_value};
		r=ipcbus_property_write_many(props,values,1,true,&cred);
		batch_value=NULL;
	}
	check(r==EACCES,"a reviewed batch write rejects a read-only transition");

out:
	if(received)ipcbus_conn_recv_finish(&recv,false);
	if(self)self->perm_override=NULL;
	if(server&&pending){
		spinlock_lock(&server->lock);
		forgot=ipcbus_pending_forget_locked(pending);
		spinlock_unlock(&server->lock);
		if(forgot)ipcbus_pending_put(pending);
	}
	if(value)ipcbus_pvalue_put(value);
	if(batch_value)ipcbus_pvalue_put(batch_value);
	if(pending)ipcbus_pending_put(pending);
	if(batch)ipcbus_property_destroy(batch);
	if(live)ipcbus_property_destroy(live);
	if(caller){ipcbus_conn_shutdown(caller);ipcbus_conn_put(caller);}
	if(server){ipcbus_conn_shutdown(server);ipcbus_conn_put(server);}
	if(self)self->mm=saved_mm;
	if(test_mm)mm_unref(test_mm);
}

static void test_review_nonroot_mode(void){
	task*self=task_current();
	ipcbus_conn*server=NULL,*caller=NULL,*caller2=NULL;
	ipcbus_property*prop=NULL;
	ipcbus_pending*pending=NULL,*pending2=NULL;
	ipcbus_pvalue*value=NULL;
	struct ipcbus_recv_ent ent[1];
	ipcbus_recv_batch batch={0};
	ipcbus_msg msg={0};
	ipcbus_src src={0};
	ipcbus_sender who={0};
	perm_cred cred,caller_cred,denied_cred;
	mm_struct*mm=NULL,*saved_mm=self?self->mm:NULL;
	const void*data;
	size_t len,n=0;
	int r;
	bool received=false,forgot=false;

	if(!check(self&&(mm=mm_new())!=NULL,"prepare non-root reviewed SET"))goto out;
	self->mm=mm;
	if(!check((server=ipcbus_conn_new(0,false,&r))!=NULL,
		"create non-root review server"))goto out;
	perm_cred_current(&cred);
	caller_cred=cred;
	caller_cred.uid=1001;
	caller_cred.gid=1001;
	caller_cred.caps=UINT64_C(1)<<NS_CAP_FOWNER;
	data=value_int(0,&len);
	src=(ipcbus_src){.kptr=data,.len=len};
	if(!check(!ipcbus_pvalue_new(&src,&who,&value),
		"make non-root reviewed value"))goto out;
	r=ipcbus_property_create(server,NULL,"/ktest/review-nonroot","Value",1,
		IPCBUS_PROP_REVIEW|IPCBUS_PROP_CAP(NS_CAP_FOWNER),0660,value,
		NULL,NULL,&prop);
	value=NULL;
	if(!check(!r,"create mode-permitted reviewed property"))goto out;
	r=ipcbus_perm_change(prop->entry,&prop->perm,&cred,
		IPCBUS_PERM_GROUP|IPCBUS_PERM_MODE,0,1001,0660,NULL,0);
	if(!check(!r,"grant reviewed property to its group"))goto out;
	self->perm_override=&caller_cred;
	if(!check((caller=ipcbus_conn_new(0,false,&r))!=NULL,
		"create non-root caller connection"))goto out;
	pending=ipcbus_pending_new(caller,prop->review,false);
	if(!check(pending!=NULL,"queue non-root reviewed SET"))goto out;
	data=value_int(8,&len);
	src=(ipcbus_src){.kptr=data,.len=len};
	msg=(ipcbus_msg){.about=prop->entry,.data=src};
	ipcbus_sender_current(&msg.who,caller);
	r=ipcbus_call_start(pending,&msg);
	if(!check(!r,"start non-root reviewed SET"))goto out;
	r=ipcbus_conn_recv(server,NULL,0,ent,ARRAY_SIZE(ent),0,0,&n,&batch);
	self->perm_override=NULL;
	received=!r&&n==1&&ent[0].type==IPCBUS_MSG_SET;
	check(received,"a mode-permitted non-root reviewed SET reaches its callback");
	if(received)ipcbus_conn_recv_finish(&batch,false);
	denied_cred=caller_cred;
	denied_cred.uid=1002;
	denied_cred.gid=1002;
	self->perm_override=&denied_cred;
	if(!check((caller2=ipcbus_conn_new(0,false,&r))!=NULL,
		"create denied reviewed caller connection"))goto out;
	pending2=ipcbus_pending_new(caller2,prop->review,false);
	if(!check(pending2!=NULL,"queue denied reviewed SET"))goto out;
	msg=(ipcbus_msg){.about=prop->entry,.data=src};
	ipcbus_sender_current(&msg.who,caller2);
	r=ipcbus_call_start(pending2,&msg);
	self->perm_override=NULL;
	if(!check(!r,"start denied reviewed SET"))goto out;
	r=ipcbus_conn_recv(server,NULL,0,ent,ARRAY_SIZE(ent),0,0,&n,&batch);
	check(!r&&!n,"deny a non-permitted reviewed SET");
	check(ipcbus_call_wait(pending2,0)==EACCES,
		"report denied reviewed SET");
out:
	if(self)self->perm_override=NULL;
	if(server&&pending){
		spinlock_lock(&server->lock);
		forgot=ipcbus_pending_forget_locked(pending);
		spinlock_unlock(&server->lock);
		if(forgot)ipcbus_pending_put(pending);
	}
	if(value)ipcbus_pvalue_put(value);
	if(pending)ipcbus_pending_put(pending);
	if(pending2)ipcbus_pending_put(pending2);
	if(prop)ipcbus_property_destroy(prop);
	if(caller2){ipcbus_conn_shutdown(caller2);ipcbus_conn_put(caller2);}
	if(caller){ipcbus_conn_shutdown(caller);ipcbus_conn_put(caller);}
	if(server){ipcbus_conn_shutdown(server);ipcbus_conn_put(server);}
	if(self)self->mm=saved_mm;
	if(mm)mm_unref(mm);
}

#ifdef CONFIG_FULL_SELFTEST
static perm_cred review_seen_cred;
static bool review_seen_cred_called;

static void capture_review_cred(const perm_cred*cred){
	review_seen_cred_called=cred!=NULL;
	if(cred)review_seen_cred=*cred;
}

static int accept_reviewed_value(ipcbus_kproperty*prop,ipcbus_view value,
	const ipcbus_sender*sender,void*priv){
	(void)prop;(void)value;(void)sender;(void)priv;
	return 0;
}
#endif

static void test_review_credential_ceiling(void){
#ifdef CONFIG_FULL_SELFTEST
	task*self=task_current();
	ipcbus_conn*caller=NULL;
	ipcbus_property*prop=NULL;
	ipcbus_pvalue*initial=NULL,*update=NULL;
	ipcbus_src src;
	ipcbus_sender who={0};
	perm_cred ceiling,live;
	mm_struct*mm=NULL,*saved_mm=self?self->mm:NULL;
	const void*data;
	size_t len;
	uint64_t version=0;
	int32_t status=0;
	int r=0;
	uint64_t cap=UINT64_C(1)<<NS_CAP_NET_ADMIN;

	if(!check(self&&(mm=mm_new())!=NULL,
		"prepare review credential ceiling check"))goto out;
	self->mm=mm;
	perm_cred_current(&ceiling);
	ceiling.uid=ceiling.ruid=1001;
	ceiling.gid=ceiling.rgid=1001;
	ceiling.caps=UINT64_C(1)<<NS_CAP_FOWNER;
	ceiling.permitted=ceiling.caps;
	ceiling.invalid=0;
	self->perm_override=&ceiling;
	caller=ipcbus_conn_new(0,false,&r);
	self->perm_override=NULL;
	if(!check(caller!=NULL,"create a caller with a limited credential ceiling"))goto out;
	data=value_int(0,&len);
	src=(ipcbus_src){.kptr=data,.len=len};
	if(!check(!ipcbus_pvalue_new(&src,&who,&initial),
		"create a kernel reviewed value"))goto out;
	r=ipcbus_property_create(NULL,NULL,"/ktest/review-ceiling","Value",1,
		IPCBUS_PROP_REVIEW|IPCBUS_PROP_CAP(NS_CAP_FOWNER),0666,initial,
		accept_reviewed_value,NULL,&prop);
	initial=NULL;
	if(!check(!r&&prop!=NULL,"create a kernel reviewer"))goto out;
	live=ceiling;
	live.caps|=cap;
	live.permitted|=cap;
	self->perm_override=&live;
	ipcbus_sender_current(&who,caller);
	data=value_int(1,&len);
	src=(ipcbus_src){.kptr=data,.len=len};
	if(!check(!ipcbus_pvalue_new(&src,&who,&update),
		"create a reviewed write with stronger live capabilities"))goto out;
	review_seen_cred_called=false;
	ipcbus_review_cred_test_hook=capture_review_cred;
	r=ipcbus_property_write(prop,update,false,&live,caller,0,&status,&version);
	ipcbus_review_cred_test_hook=NULL;
	update=NULL;
	check(review_seen_cred_called&&r==0&&!status&&
		review_seen_cred.bus==caller->id&&
		review_seen_cred.caps==ceiling.caps&&
		review_seen_cred.permitted==ceiling.permitted,
		"kernel review receives the live credential bounded by its bus ceiling");
out:
	ipcbus_review_cred_test_hook=NULL;
	if(self)self->perm_override=NULL,self->mm=saved_mm;
	if(initial)ipcbus_pvalue_put(initial);
	if(update)ipcbus_pvalue_put(update);
	if(prop)ipcbus_property_destroy(prop);
	if(caller){ipcbus_conn_shutdown(caller);ipcbus_conn_put(caller);}
	if(mm)mm_unref(mm);
#endif
}

static void test_monitor_credential_stamp(void){
#ifdef CONFIG_FULL_SELFTEST
	task*self=task_current();
	ipcbus_conn*conn=NULL;
	ipcbus_sub*monitor=NULL;
	ipcbus_kmethod*method=NULL;
	perm_cred receiver;
	const perm_cred*saved_override=self?self->perm_override:NULL;
	struct ipcbus_recv_ent ent={0};
	ipcbus_recv_batch batch={0};
	const struct ipcbus_msg_hdr*msg=NULL;
	const void*data;
	uint8_t reply[IPCBUS_REPLY_INLINE];
	size_t len=0,reply_len=0,count=0;
	unsigned calls=0;
	int status=0;
	int error=0,r=0;
	bool policy=false;
	const char*prefix="/ktest/ipcbus-monitor-credential";
	if(!check(self!=NULL,"prepare a non-root monitor receiver"))return;
	perm_cred_current(&receiver);
	receiver.uid=receiver.ruid=1001;
	receiver.gid=receiver.rgid=1001;
	receiver.ngroups=0;
	receiver.caps=receiver.permitted=0;
	receiver.service_grants=0;
	receiver.role=AUX_ROLE_NONE;
	receiver.role_unit[0]=0;
	receiver.invalid=0;
	receiver.bus=0;
	if(!check(!ipcbus_policy_set(prefix,receiver.uid,-1),
		"allow the non-root monitor to see the test event"))goto out;
	policy=true;
	self->perm_override=&receiver;
	conn=ipcbus_conn_new(0,false,&error);
	if(!check(conn!=NULL,"create a non-root monitor connection"))goto out;
	receiver.bus=conn->id;
	if(!check(!ipcbus_kconn_subscribe_ex(conn,prefix,NULL,IPCBUS_REG_MONITOR,0,
		&monitor),"subscribe the non-root monitor receiver"))goto out;
	/* A monitor hears calls only of methods it may call itself. */
	if(!check(!ipcbus_kmethod_create_mode(prefix,"Call",0,0755,echo,&calls,&method),
		"create a method under the monitored prefix"))goto out;
	data=value_int(1,&len);
	if(!check(!ipcbus_kconn_call(NULL,prefix,"Call",data,len,reply,sizeof(reply),
		&reply_len,&status,0)&&status==7&&calls==1,
		"call the monitored method"))goto out;
	r=ipcbus_conn_recv_as(conn,NULL,0,&ent,1,0,0,&receiver,&count,&batch);
	if(!r){
		if(count)msg=ipcbus_kconn_msg(conn,ent.off);
		check(count==1&&ent.type==IPCBUS_MSG_CALL&&msg&&
			(msg->flags&IPCBUS_MSGF_MONITOR),
			"a non-root monitor receives a method call with a non-null caller credential");
		ipcbus_conn_recv_finish(&batch,true);
	}else check(false,
		"a non-root monitor receives a method call with a non-null caller credential");
out:
	if(self)self->perm_override=saved_override;
	if(policy)ipcbus_policy_remove(prefix);
	if(monitor)ipcbus_sub_destroy(monitor);
	if(method)ipcbus_kmethod_destroy(method);
	if(conn){ipcbus_conn_shutdown(conn);ipcbus_conn_put(conn);}
#endif
}

#ifdef CONFIG_FULL_SELFTEST
static bool reap(task*thread,int*code);

typedef struct ipcbus_bind_order_test{
	ipcbus_conn*recipient;
	ipcbus_conn*manager;
	ipcbus_conn*lease;
	ipcbus_kchannel*channel;
	const char*path;
	uint64_t generation;
	const void*data;
	size_t len;
	completion sender_reserved;
	bool reserve_entered;
	bool entry_ref_done;
	bool send_done;
	bool order_observed;
	bool bind_started;
	unsigned send_stage;
	unsigned timeout_phase,timeout_stage;
	int bind_result,send_result;
}ipcbus_bind_order_test;

static ipcbus_bind_order_test*active_bind_order_test;

static int bind_order_timeout(ipcbus_bind_order_test*test,unsigned phase){
	__atomic_store_n(&test->timeout_stage,
		__atomic_load_n(&test->send_stage,__ATOMIC_ACQUIRE),__ATOMIC_RELEASE);
	__atomic_store_n(&test->timeout_phase,phase,__ATOMIC_RELEASE);
	return ETIMEDOUT;
}

static void note_bind_order_reserve(ipcbus_conn*conn,unsigned phase){
	ipcbus_bind_order_test*test=__atomic_load_n(&active_bind_order_test,__ATOMIC_ACQUIRE);
	if(test&&conn==test->recipient){
		if(phase<2)assert(spinlock_locked(&conn->lock));
		if(phase==0){
			__atomic_store_n(&test->reserve_entered,true,__ATOMIC_RELEASE);
			complete(&test->sender_reserved);
			uint64_t deadline=timer_read_milliseconds()+30000;
			while(!__atomic_load_n(&test->bind_started,__ATOMIC_ACQUIRE)){
				if(timer_read_milliseconds()>=deadline){
					(void)bind_order_timeout(test,3);
					break;
				}
				cpu_relax();
			}
		}else if(phase==1)
			__atomic_store_n(&test->entry_ref_done,true,__ATOMIC_RELEASE);
		else __atomic_store_n(&test->send_stage,phase,__ATOMIC_RELEASE);
	}
}

static int wait_bind_order_send(ipcbus_conn*conn){
	ipcbus_bind_order_test*test=__atomic_load_n(&active_bind_order_test,__ATOMIC_ACQUIRE);
	uint64_t deadline;
	if(!test||conn!=test->recipient)return 0;
	assert(spinlock_locked(&ipcbus_ns_lock));
	__atomic_store_n(&test->bind_started,true,__ATOMIC_RELEASE);
	deadline=timer_read_milliseconds()+30000;
	while(!__atomic_load_n(&test->send_done,__ATOMIC_ACQUIRE)){
		if(timer_read_milliseconds()>=deadline)return bind_order_timeout(test,4);
		cpu_relax();
	}
	test->order_observed=true;
	return 0;
}

static int bind_order_sender(void*arg){
	ipcbus_bind_order_test*test=arg;
	test->send_result=ipcbus_kchannel_send(test->channel,test->data,test->len);
	__atomic_store_n(&test->send_done,true,__ATOMIC_RELEASE);
	return 0;
}

static int bind_order_binder(void*arg){
	ipcbus_bind_order_test*test=arg;
	task_current()->aux_role=AUX_ROLE_MANAGER;
	test->bind_result=ipcbus_path_bind(test->manager,test->recipient,
		test->path,test->lease->id,test->generation);
	return 0;
}

static task*spawn_bound(const char*name,runnable_t*fn,void*arg,int cpu){
	task*thread=task_create_kernel_ex(name,fn,arg,TASK_PRIORITY_DEFAULT,false);
	if(!thread)return NULL;
	if(!(thread->signals=signal_state_new())||task_bind_cpu(thread,cpu)||
		task_start(thread)){
		task_free(thread);
		return NULL;
	}
	return thread;
}

static bool lock_order_bound_generation(const char*path,uint64_t*generation){
	ipcbus_entry*entry=NULL;
	bool found=false;
	if(ipcbus_entry_get(IPCBUS_KIND_PATH,path,"",false,&entry))return false;
	spinlock_lock(&ipcbus_ns_lock);
	if(entry->security){
		*generation=entry->security->generation;
		found=true;
	}
	spinlock_unlock(&ipcbus_ns_lock);
	ipcbus_entry_put(entry);
	return found;
}

static void test_path_bind_lock_order(void){
	task*self=task_current();
	uint8_t role=self->aux_role;
	char unit[sizeof(self->aux_role_unit)];
	cpumask_t online;
	int first,second,error=0;
	ipcbus_conn*manager=NULL,*lease=NULL;
	uint64_t generation=0;
	const void*data;
	size_t len;
	unsigned failed_before=failed;
	unsigned completed=0;
	strlcpy(unit,self->aux_role_unit,sizeof(unit));
	numa_cpu_mask(&online);
	first=cpumask_first(&online);
	second=first<0?-1:cpumask_next(&online,(unsigned)first);
	if(first<0||second<0){
		log_info("IPCBUS lock order SMP self-test skipped: fewer than two CPUs");
		return;
	}
	self->aux_role=AUX_ROLE_MANAGER;
	manager=ipcbus_conn_new(0,true,&error);
	lease=ipcbus_conn_new(0,true,&error);
	if(!check(manager&&lease,"create path bind and lease connections"))goto out;
	data=value_int(7,&len);
	for(unsigned i=0;i<32;i++){
		ipcbus_bind_order_test test={
			.manager=manager,.lease=lease,.data=data,.len=len,
			.sender_reserved=completion_initiator("ipcbus-about-sender-reserved"),
		};
		ipcbus_conn*recipient=NULL;
		ipcbus_sub*monitor=NULL;
		ipcbus_kchannel*channel=NULL;
		task*binder=NULL,*sender=NULL;
		char path[80];
		int release_result=0;
		bool reserved=false;
		snprintf(path,sizeof(path),"/ktest/ipcbus-lock-order/%u",i);
		if(!check(!ipcbus_path_reserve(manager,path,"lock-order",&generation),
			"reserve an isolated path for the SMP lock order check"))goto round_out;
		reserved=true;
		recipient=ipcbus_conn_new(0,true,&error);
		if(!check(recipient!=NULL,"create the monitored recipient"))goto round_out;
		test.recipient=recipient;
		test.path=path;
		test.generation=generation;
		if(!check(!ipcbus_kconn_subscribe_ex(recipient,"/ktest/ipcbus-lock-order",
			NULL,IPCBUS_REG_MONITOR,i,&monitor),"install a monitor for about messages"))goto round_out;
		if(!check(!ipcbus_kchannel_create(path,"Event",&channel),
			"create an event source under the reserved path"))goto round_out;
		test.channel=channel;
		__atomic_store_n(&active_bind_order_test,&test,__ATOMIC_RELEASE);
		ipcbus_conn_reserve_test_hook=note_bind_order_reserve;
		ipcbus_path_bind_test_hook=wait_bind_order_send;
		sender=spawn_bound("ipcbus-about-send",bind_order_sender,&test,second);
		if(!check(sender!=NULL,"start the about sender on its CPU"))goto round_out;
		check(!wait_for_completion_timeout(&test.sender_reserved,30000),
			"pause the about sender while it holds the recipient lock");
		binder=spawn_bound("ipcbus-bind-order",bind_order_binder,&test,first);
		check(binder!=NULL,"start PATH_BIND while the about sender is ready");
		if(binder){
			int code=-1;
			check(reap(binder,&code)&&!code,"join PATH_BIND worker");
			if(test.bind_result)
				__atomic_store_n(&test.bind_started,true,__ATOMIC_RELEASE);
		}else __atomic_store_n(&test.bind_started,true,__ATOMIC_RELEASE);
		if(sender){
			int code=-1;
			check(reap(sender,&code)&&!code,"join about event sender");
			sender=NULL;
		}
		if(reserved&&test.bind_result==0)
			check(lock_order_bound_generation(path,&generation),
				"read the lock order reservation generation after bind");
		ipcbus_path_bind_test_hook=NULL;
		ipcbus_conn_reserve_test_hook=NULL;
		__atomic_store_n(&active_bind_order_test,NULL,__ATOMIC_RELEASE);
		if(!test.order_observed||test.bind_result||test.send_result)
			log_info("IPCBUS lock order state: order=%u reserved=%u entry_ref=%u stage=%u timeout=%u/%u sent=%u bind=%d send=%d",
				(unsigned)test.order_observed,
				(unsigned)__atomic_load_n(&test.reserve_entered,__ATOMIC_ACQUIRE),
				(unsigned)__atomic_load_n(&test.entry_ref_done,__ATOMIC_ACQUIRE),
				__atomic_load_n(&test.send_stage,__ATOMIC_ACQUIRE),
				__atomic_load_n(&test.timeout_phase,__ATOMIC_ACQUIRE),
				__atomic_load_n(&test.timeout_stage,__ATOMIC_ACQUIRE),
				(unsigned)__atomic_load_n(&test.send_done,__ATOMIC_ACQUIRE),
				test.bind_result,test.send_result);
		if(check(test.order_observed&&
			__atomic_load_n(&test.send_done,__ATOMIC_ACQUIRE)&&
			test.bind_result==0&&!test.send_result,
			"PATH_BIND follows ns_lock before conn_lock while an about send completes"))
			completed++;
round_out:
		ipcbus_path_bind_test_hook=NULL;
		ipcbus_conn_reserve_test_hook=NULL;
		__atomic_store_n(&active_bind_order_test,NULL,__ATOMIC_RELEASE);
		if(monitor)ipcbus_sub_destroy(monitor);
		if(channel)ipcbus_kchannel_destroy(channel);
		if(reserved)release_result=ipcbus_path_release(manager,path,"lock-order",generation);
		if(reserved)check(!release_result,"release the SMP lock order reservation");
		if(recipient){
			ipcbus_conn_shutdown(recipient);
			ipcbus_conn_put(recipient);
		}
		if(failed>failed_before)break;
	}
out:
	ipcbus_path_bind_test_hook=NULL;
	ipcbus_conn_reserve_test_hook=NULL;
	__atomic_store_n(&active_bind_order_test,NULL,__ATOMIC_RELEASE);
	if(manager){ipcbus_conn_shutdown(manager);ipcbus_conn_put(manager);}
	if(lease){ipcbus_conn_shutdown(lease);ipcbus_conn_put(lease);}
	self->aux_role=role;
	strlcpy(self->aux_role_unit,unit,sizeof(unit));
	if(completed)log_info("IPCBUS lock order SMP self-test: %u iterations",completed);
}
#endif

#ifdef CONFIG_FULL_SELFTEST
static int ipcbus_review_selftest(void){
	passed=failed=0;
	ipcbus_writer_init(&tw,NULL,0);
	test_review_credential_ceiling();
	test_monitor_credential_stamp();
	test_path_bind_lock_order();
	ipcbus_writer_fini(&tw);
	log_info("IPCBUS review self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(ipcbus_review,"ipcbus-review",
	"IPCBUS credential and lock-order regressions",ipcbus_review_selftest,
	SELFTEST_DEFAULT);
#endif

// a change reported to an unread subscriber never overtakes what was sent before it
static void test_order(void){
	struct ipcbus_recv_ent e[8];
	ipcbus_kproperty*p=NULL;
	ipcbus_kchannel*ch=NULL;
	ipcbus_ksub*s=NULL,*w=NULL;
	ipcbus_kconn*c=NULL;
	const void*data;
	size_t len,n=0;
	int r;
	if(!check(!ipcbus_kconn_create(0,&c),"create a connection that reads late"))return;
	check(!ipcbus_kconn_watch(c,PATH,"Order",1,&w),"watch a property before it exists");
	data=value_int(1,&len);
	check(!ipcbus_kproperty_create(PATH,"Order",0,data,len,NULL,NULL,&p),"create it");
	data=value_int(2,&len);
	check(!ipcbus_kproperty_set(p,data,len),"write it");
	ipcbus_kproperty_destroy(p);
	r=ipcbus_kconn_recv(c,NULL,0,e,8,0,&n);
	check(!r&&n==4&&e[0].type==IPCBUS_MSG_UP&&changed_is(c,&e[1],1,NULL)&&changed_is(c,&e[2],2,NULL)&&
		e[3].type==IPCBUS_MSG_HANGUP,"a watcher reading late sees UP, both values, then HANGUP");
	release_all(c,e,n);
	check(!ipcbus_kconn_subscribe(c,PATH,"Order",2,&s),"subscribe to a channel before it exists");
	if(!check(!ipcbus_kchannel_create(PATH,"Order",&ch),"create it"))goto out;
	data=value_int(1,&len);
	ipcbus_kchannel_send(ch,data,len);
	ipcbus_kchannel_destroy(ch);
	ch=NULL;
	if(!check(!ipcbus_kchannel_create(PATH,"Order",&ch),"create it again"))goto out;
	data=value_int(2,&len);
	ipcbus_kchannel_send(ch,data,len);
	r=ipcbus_kconn_recv(c,NULL,0,e,8,0,&n);
	check(!r&&n==5&&e[0].type==IPCBUS_MSG_UP&&e[1].type==IPCBUS_MSG_EVENT&&e[2].type==IPCBUS_MSG_HANGUP&&
		e[3].type==IPCBUS_MSG_UP&&e[4].type==IPCBUS_MSG_EVENT,"a subscriber reading late sees each event in its channel's life");
	release_all(c,e,n);
	data=value_int(3,&len);
	ipcbus_kchannel_send(ch,data,len);
	if(!ipcbus_kconn_recv(c,NULL,0,e,8,0,&n)&&n==1){
		uint32_t release[2]={e[0].handle^0x10000U,e[0].handle},held;
		struct ipcbus_info info;
		// one held, one the same size queued
		ipcbus_conn_info(c,&info);
		held=info.pool_used;
		ipcbus_kchannel_send(ch,data,len);
		check(ipcbus_kconn_recv(c,release,2,e,8,0,&n)==EINVAL&&!n,"a handle not to release fails the receive");
		ipcbus_conn_info(c,&info);
		check(held&&info.pool_used==held&&info.queued==1,"the good one went back, and nothing was received");
		r=ipcbus_kconn_recv(c,NULL,0,e,8,0,&n);
		release_all(c,e,n);
		ipcbus_conn_info(c,&info);
		check(!info.pool_used,"the pool is empty again");
	}
	out:
	if(ch)ipcbus_kchannel_destroy(ch);
	if(s)ipcbus_ksub_destroy(s);
	if(w)ipcbus_ksub_destroy(w);
	ipcbus_kconn_destroy(c);
}

#define SUB PATH "/sub"

// a message of a type for a cookie, about a name under SUB when name is given
static bool msg_is(ipcbus_kconn*c,const struct ipcbus_recv_ent*e,uint32_t type,uint64_t cookie,const char*name,uint16_t kind,uint16_t flags){
	const struct ipcbus_msg_hdr*h;
	const char*path,*n;
	if(e->type!=type||e->cookie!=cookie)return false;
	if(!name)return true;
	if(!(h=ipcbus_kconn_msg(c,e->off))||!(path=ipcbus_kconn_msg_name(h,&n)))return false;
	return !strcmp(path,SUB)&&!strcmp(n,name)&&h->kind==kind&&(h->flags&IPCBUS_MSGF_MONITOR)==flags;
}

static size_t take(ipcbus_kconn*c,struct ipcbus_recv_ent*e){
	size_t n=0;
	if(ipcbus_kconn_recv(c,NULL,0,e,8,0,&n))return 0;
	return n;
}

static size_t take_as(ipcbus_conn*c,const perm_cred*caller,
	struct ipcbus_recv_ent*e,size_t cap){
	ipcbus_recv_batch batch={0};
	size_t count=0;
	int r=ipcbus_conn_recv_as(c,NULL,0,e,cap,0,0,caller,&count,&batch);
	if(r==EAGAIN)return 0;
	if(r)return SIZE_MAX;
	if(batch.count)ipcbus_conn_recv_finish(&batch,false);
	return count;
}

#ifdef CONFIG_FULL_SELFTEST
static ipcbus_kchannel*monitor_revoke_channel;
static int monitor_revoke_result;

/* Runs once the first target has its copy, before the next one is checked again. */
static void monitor_revoke_hook(ipcbus_conn*conn,unsigned phase){
	ipcbus_kchannel*channel=monitor_revoke_channel;
	(void)conn;
	if(phase!=2||!channel)return;
	monitor_revoke_channel=NULL;
	monitor_revoke_result=ipcbus_kchannel_set_perm(channel,0,0,0,NULL,0);
}
#endif

/* A monitor that loses its right to a channel after it was selected gets nothing. */
static void test_monitor_delivery_recheck(void){
#ifdef CONFIG_FULL_SELFTEST
	static const char path[]="/ktest/ipcbus-monitor-recheck";
	task*self=task_current();
	const perm_cred*saved_override=self->perm_override;
	perm_cred receiver;
	ipcbus_kconn*first=NULL;
	ipcbus_ksub*first_sub=NULL;
	ipcbus_conn*conn=NULL;
	ipcbus_sub*monitor=NULL;
	ipcbus_kchannel*channel=NULL;
	struct ipcbus_recv_ent ent={0};
	struct ipcbus_info info;
	const void*data;
	size_t len;
	int error=0;
	bool policy=false;
	perm_cred_current(&receiver);
	receiver.uid=receiver.ruid=1001;
	receiver.gid=receiver.rgid=1001;
	receiver.ngroups=0;
	receiver.caps=receiver.permitted=0;
	receiver.service_grants=0;
	receiver.role=AUX_ROLE_NONE;
	receiver.role_unit[0]=0;
	receiver.kernel=false;
	receiver.invalid=0;
	receiver.bus=0;
	if(!check(!ipcbus_kchannel_create_mode(path,"Event",0444,&channel)&&
		!ipcbus_kconn_create(0,&first)&&!ipcbus_kconn_subscribe(first,path,"Event",1,&first_sub),
		"create a channel and a subscriber that is served first"))goto out;
	if(!check(!ipcbus_policy_set(path,receiver.uid,-1),"let the monitor see the channel"))goto out;
	policy=true;
	self->perm_override=&receiver;
	conn=ipcbus_conn_new(0,false,&error);
	if(!check(conn!=NULL,"create the monitor's connection"))goto out;
	receiver.bus=conn->id;
	if(!check(!ipcbus_kconn_subscribe_ex(conn,path,NULL,IPCBUS_REG_MONITOR,2,&monitor),
		"monitor the channel without privilege"))goto out;
	data=value_int(1,&len);
	check(!ipcbus_kchannel_send(channel,data,len)&&take_as(conn,&receiver,&ent,1)==1&&
		ent.type==IPCBUS_MSG_EVENT,"the monitor gets an event it may read");
	monitor_revoke_result=-1;
	monitor_revoke_channel=channel;
	ipcbus_conn_reserve_test_hook=monitor_revoke_hook;
	data=value_int(2,&len);
	(void)ipcbus_kchannel_send(channel,data,len);
	ipcbus_conn_reserve_test_hook=NULL;
	/* The queue itself: a receive checks the reader again and would hide a late event. */
	ipcbus_conn_info(conn,&info);
	check(!monitor_revoke_channel&&!monitor_revoke_result&&!info.queued,
		"nothing is queued for a monitor revoked between selection and delivery");
out:
	ipcbus_conn_reserve_test_hook=NULL;
	monitor_revoke_channel=NULL;
	self->perm_override=saved_override;
	if(policy)ipcbus_policy_remove(path);
	if(monitor)ipcbus_sub_destroy(monitor);
	if(conn){ipcbus_conn_shutdown(conn);ipcbus_conn_put(conn);}
	if(first_sub)ipcbus_ksub_destroy(first_sub);
	if(first)ipcbus_kconn_destroy(first);
	if(channel)ipcbus_kchannel_destroy(channel);
#endif
}

// watching a method, names under a prefix, events and changes under it, monitoring it, and sending to one bus
static void test_prefix(void){
	struct ipcbus_recv_ent e[8];
	ipcbus_ksub*s[5]={0},*t1=NULL,*t2=NULL;
	ipcbus_kconn*c=NULL,*c1=NULL,*c2=NULL;
	ipcbus_kproperty*p=NULL;
	ipcbus_kchannel*ch=NULL;
	ipcbus_kmethod*m=NULL,*secret=NULL;
	ipcbus_conn*private_conn=NULL;
	ipcbus_sub*private_names=NULL;
	ipcbus_kproperty*private_property=NULL;
	unsigned calls=0;
	uint64_t reply[8];
	const void*data;
	size_t len,n,reply_len;
	int status;
	if(!check(!ipcbus_kconn_create(0,&c),"create a connection to watch from"))return;
	check(!ipcbus_kconn_subscribe_ex(c,SUB,"M",IPCBUS_REG_METHOD,1,&s[0])&&
		!ipcbus_kconn_subscribe_ex(c,PATH,NULL,IPCBUS_REG_NAMES,2,&s[1])&&
		!ipcbus_kconn_subscribe_ex(c,PATH,NULL,IPCBUS_REG_PREFIX,3,&s[2])&&
		!ipcbus_kconn_subscribe_ex(c,PATH,NULL,IPCBUS_REG_PREFIX|IPCBUS_REG_PROPERTY,4,&s[3])&&
		!ipcbus_kconn_subscribe_ex(c,PATH,NULL,IPCBUS_REG_MONITOR,5,&s[4]),
		"watch a method, names, events and changes under a prefix, and monitor it");
	check(ipcbus_kconn_subscribe_ex(c,PATH,NULL,IPCBUS_REG_NAMES|IPCBUS_REG_MONITOR,6,&t1)==EINVAL&&
		ipcbus_kconn_subscribe_ex(c,PATH,NULL,IPCBUS_REG_PREFIX|IPCBUS_REG_METHOD,6,&t1)==EINVAL,"subscriptions take one meaning");
	check(!take(c,e),"none of them hears anything yet");
	if(!check(!ipcbus_kmethod_create(SUB,"M",echo,&calls,&m),"create the method"))goto out;
	n=take(c,e);
	check(n==2&&msg_is(c,&e[0],IPCBUS_MSG_UP,1,NULL,0,0)&&msg_is(c,&e[1],IPCBUS_MSG_UP,2,"M",IPCBUS_OBJ_METHOD,0),
		"a method coming up is told to its watcher, and to names under it");
	release_all(c,e,n);
	if(!check(!ipcbus_kchannel_create(SUB,"C",&ch),"create a channel"))goto out;
	n=take(c,e);
	check(n==1&&msg_is(c,&e[0],IPCBUS_MSG_UP,2,"C",IPCBUS_OBJ_CHANNEL,0),"and so is a channel");
	release_all(c,e,n);
	data=value_int(7,&len);
	ipcbus_kchannel_send(ch,data,len);
	n=take(c,e);
	check(n==2&&msg_is(c,&e[0],IPCBUS_MSG_EVENT,3,"C",IPCBUS_OBJ_CHANNEL,0)&&
		msg_is(c,&e[1],IPCBUS_MSG_EVENT,5,"C",IPCBUS_OBJ_CHANNEL,IPCBUS_MSGF_MONITOR),
		"an event goes to the prefix's subscriber, named, and to its monitor");
	release_all(c,e,n);
	data=value_string("seen",&len);
	check(!ipcbus_kconn_call(NULL,SUB,"M",data,len,reply,sizeof(reply),&reply_len,&status,0)&&status==7,"call the method");
	n=take(c,e);
	check(n==2&&msg_is(c,&e[0],IPCBUS_MSG_CALL,5,"M",IPCBUS_OBJ_METHOD,IPCBUS_MSGF_MONITOR)&&
		msg_is(c,&e[1],IPCBUS_MSG_REPLY,5,"M",IPCBUS_OBJ_METHOD,IPCBUS_MSGF_MONITOR)&&
		is_string(ipcbus_kconn_value(c,&e[0]),"seen")&&is_string(ipcbus_kconn_value(c,&e[1]),"seen"),
		"the monitor sees the call and its answer");
	release_all(c,e,n);
	if(check(!ipcbus_kmethod_create_ex(SUB,"S",IPCBUS_REG_SECRET,echo,&calls,&secret),
		"create a secret method")){
		n=take(c,e);
		release_all(c,e,n);
		data=value_string("password1",&len);
		check(!ipcbus_kconn_call(NULL,SUB,"S",data,len,reply,sizeof(reply),&reply_len,
			&status,0)&&status==7&&
			is_string(ipcbus_view_root(reply,reply_len,NULL),"password1"),
			"a secret method still receives its call and answers");
		check(!take(c,e),"a secret method's call and answer stay out of monitors");
		ipcbus_kmethod_destroy(secret);
		secret=NULL;
		n=take(c,e);
		release_all(c,e,n);
	}
	data=value_int(9,&len);
	if(!check(!ipcbus_kproperty_create(SUB,"P",0,data,len,NULL,NULL,&p),"create a property"))goto out;
	n=take(c,e);
	check(n==3&&msg_is(c,&e[0],IPCBUS_MSG_UP,2,"P",IPCBUS_OBJ_PROPERTY,0)&&
		msg_is(c,&e[1],IPCBUS_MSG_CHANGED,4,"P",IPCBUS_OBJ_PROPERTY,0)&&changed_is(c,&e[1],9,NULL)&&
		msg_is(c,&e[2],IPCBUS_MSG_CHANGED,5,"P",IPCBUS_OBJ_PROPERTY,IPCBUS_MSGF_MONITOR),
		"a property's value goes to the prefix's watcher and its monitor");
	release_all(c,e,n);
	ipcbus_kproperty_destroy(p);
	p=NULL;
	ipcbus_kchannel_destroy(ch);
	ch=NULL;
	ipcbus_kmethod_destroy(m);
	m=NULL;
	n=take(c,e);
	check(n==4&&msg_is(c,&e[0],IPCBUS_MSG_HANGUP,2,"P",IPCBUS_OBJ_PROPERTY,0)&&
		msg_is(c,&e[1],IPCBUS_MSG_HANGUP,2,"C",IPCBUS_OBJ_CHANNEL,0)&&msg_is(c,&e[2],IPCBUS_MSG_HANGUP,1,NULL,0,0)&&
		msg_is(c,&e[3],IPCBUS_MSG_HANGUP,2,"M",IPCBUS_OBJ_METHOD,0),"and each going, in order");
	release_all(c,e,n);
	/* A name watcher without the property's capability must not learn its
	 * private name from either the creation or the destruction notice. */
	{
		task*self=task_current();
		const perm_cred*saved_override=self?self->perm_override:NULL;
		perm_cred private_cred;
		int error=0;
		perm_cred_current(&private_cred);
		private_cred.uid=private_cred.ruid=1001;
		private_cred.gid=private_cred.rgid=1001;
		private_cred.caps=private_cred.permitted=0;
		private_cred.invalid=0;
		if(self)self->perm_override=&private_cred;
		private_conn=ipcbus_conn_new(0,false,&error);
		if(self)self->perm_override=saved_override;
		if(check(private_conn!=NULL,"create an unprivileged property name watcher")){
			private_cred.bus=private_conn->id;
			/* Stamp the name subscription with the same unprivileged
			 * credential used when receiving its notices. */
			if(self)self->perm_override=&private_cred;
			error=ipcbus_sub_create_prefix(private_conn,NULL,IPCBUS_SUB_NAMES,
				IPCBUS_KIND_PROPERTY,SUB,6,&private_names);
			if(self)self->perm_override=saved_override;
			if(!check(!error,"watch property names without the required capability"))
				goto private_done;
			data=value_int(11,&len);
			check(!ipcbus_kproperty_create(SUB,"Private",IPCBUS_PROP_CAP(NS_CAP_FOWNER),
				data,len,NULL,NULL,&private_property),
				"create a capability-gated property for the name watcher");
			if(private_property){
				n=take(c,e);
				release_all(c,e,n);
				check(!take_as(private_conn,&private_cred,e,ARRAY_SIZE(e)),
					"an unreadable property sends no name UP");
				/* Enough refused subscriptions to use up the user's quota, were each kept charged. */
				unsigned refused=0;
				/* Only a user task without CAP_SYS_RESOURCE is counted against its user. */
				mm_struct*saved_mm=self->mm,*user_mm=mm_new();
				uid_t saved_euid=self->euid;
				uint64_t saved_caps=self->cap_effective;
				if(user_mm)self->mm=user_mm;
				self->euid=1001;
				self->cap_effective=0;
				self->perm_override=&private_cred;
				for(unsigned i=0;i<600U;i++){
					ipcbus_sub*none=NULL;
					int denied=ipcbus_sub_create_prefix(private_conn,NULL,IPCBUS_SUB_PREFIX,
						IPCBUS_KIND_PROPERTY,SUB,100U+i,&none);
					if(denied==EACCES)refused++;
					if(!denied)ipcbus_sub_destroy(none);
				}
				self->perm_override=saved_override;
				self->mm=saved_mm;
				self->euid=saved_euid;
				self->cap_effective=saved_caps;
				if(user_mm)mm_unref(user_mm);
				check(user_mm&&refused==600U,"a refused prefix subscription gives its quota back");
				ipcbus_kproperty_destroy(private_property);
				private_property=NULL;
				n=take(c,e);
				release_all(c,e,n);
				check(!take_as(private_conn,&private_cred,e,ARRAY_SIZE(e)),
					"destroying an unreadable property sends no name HANGUP");
			}
		}
	private_done:
		if(self)self->perm_override=saved_override;
	}
	// an event for one bus only
	if(check(!ipcbus_kconn_create(0,&c1)&&!ipcbus_kconn_create(0,&c2)&&!ipcbus_kchannel_create(SUB,"C",&ch)&&
		!ipcbus_kconn_subscribe(c1,SUB,"C",1,&t1)&&!ipcbus_kconn_subscribe(c2,SUB,"C",1,&t2),"two buses subscribe")){
		take(c1,e);
		take(c2,e);
		data=value_int(1,&len);
		check(!ipcbus_kchannel_send_to(ch,c2->id,data,len)&&!take(c1,e)&&(n=take(c2,e))==1&&e[0].type==IPCBUS_MSG_EVENT,
			"an event sent to one bus reaches it alone");
		release_all(c2,e,n);
		n=take(c,e);
		check(n==2&&msg_is(c,&e[0],IPCBUS_MSG_UP,2,"C",IPCBUS_OBJ_CHANNEL,0)&&
			msg_is(c,&e[1],IPCBUS_MSG_EVENT,5,"C",IPCBUS_OBJ_CHANNEL,IPCBUS_MSGF_MONITOR),"though monitors see it");
		release_all(c,e,n);
	}
	out:
	if(t1)ipcbus_ksub_destroy(t1);
	if(t2)ipcbus_ksub_destroy(t2);
	if(ch)ipcbus_kchannel_destroy(ch);
	if(p)ipcbus_kproperty_destroy(p);
	if(secret)ipcbus_kmethod_destroy(secret);
	if(m)ipcbus_kmethod_destroy(m);
	for(unsigned i=0;i<5;i++)if(s[i])ipcbus_ksub_destroy(s[i]);
	ipcbus_kconn_destroy(c);
	if(c1)ipcbus_kconn_destroy(c1);
	if(c2)ipcbus_kconn_destroy(c2);
	if(private_property)ipcbus_kproperty_destroy(private_property);
	if(private_names)ipcbus_sub_destroy(private_names);
	if(private_conn){ipcbus_conn_shutdown(private_conn);ipcbus_conn_put(private_conn);}
}

// List under a prefix, NULL for everything: its status, the answer in reply
static int list_under(const char*prefix,uint64_t*reply,size_t cap,size_t*len){
	const void*data=NULL;
	size_t dlen=0;
	int status=0;
	ipcbus_writer_reset(&tw);
	if(prefix){
		ipcbus_write_map_begin(&tw);
		ipcbus_write_key(&tw,"prefix");
		ipcbus_write_string(&tw,prefix);
		ipcbus_write_map_end(&tw);
		data=finish(&dlen);
	}
	if(ipcbus_kconn_call(NULL,"/bus","List",data,dlen,reply,cap,len,&status,0))return INT32_MIN;
	return status;
}

// the entry List gave for a name, an invalid view if none
static ipcbus_view listed(ipcbus_view list,const char*name){
	for(size_t i=0;i<ipcbus_view_count(list);i++){
		ipcbus_view one=ipcbus_view_at(list,i);
		if(is_string(ipcbus_view_get(one,"name"),name))return one;
	}
	return (ipcbus_view){0};
}

static bool root_pages(void){
	static uint64_t reply[IPCBUS_LIST_PAGE_BYTES/8];
	ipcbus_view next={0};
	unsigned total=0;
	bool found=false;
	for(unsigned page=0;page<4096;page++){
		const void*data;
		size_t len;
		int status=0;
		ipcbus_writer_reset(&tw);
		ipcbus_write_map_begin(&tw);
		ipcbus_write_key(&tw,"prefix");ipcbus_write_string(&tw,"/");
		if(next.at){ipcbus_write_key(&tw,"cursor");ipcbus_write_view(&tw,next);}
		ipcbus_write_map_end(&tw);
		if(ipcbus_writer_finish(&tw,&data,&len)||
		   selftest_wait_call(NULL,"/bus","ListPage",data,len,reply,sizeof(reply),&len,&status,0)||status<0)return false;
		ipcbus_view result=ipcbus_view_root(reply,len,NULL),rows=ipcbus_view_get(result,"entries");
		if(ipcbus_view_type(rows)!=IPCBUS_TYPE_ARRAY||(size_t)status!=ipcbus_view_count(rows))return false;
		total+=(unsigned)status;
		if(listed(rows,"List").at)found=true;
		next=ipcbus_view_get(result,"next");
		if(ipcbus_view_is_null(next))return total>=5&&found;
		if(ipcbus_view_type(next)!=IPCBUS_TYPE_MAP)return false;
	}
	return false;
}

static bool missing_method(const char*path,const char*name){
	static uint64_t reply[16];
	size_t len=0;
	int status=0;
	return ipcbus_kconn_call(NULL,path,name,NULL,0,reply,sizeof(reply),&len,&status,0)==ENOENT;
}

static int peer_property_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	(void)read;
	(void)priv;
	ipcbus_write_string(w,"peer");
	return w->error;
}

static void test_bus(void){
	static uint64_t reply[256];
	const void*data;
	ipcbus_view root;
	size_t len=0;
	int status=0;
	data=value_string("ping",&len);
	check(!ipcbus_kconn_call(NULL,"/bus","Ping",data,len,reply,sizeof(reply),&len,&status,0)&&
		!status&&is_string(ipcbus_view_root(reply,len,NULL),"ping"),"the bus Ping answers its caller");
	status=list_under("/bus",reply,sizeof(reply),&len);
	root=ipcbus_view_root(reply,len,NULL);
	check(status==4&&listed(root,"List").at&&listed(root,"ListPage").at&&
		listed(root,"Properties").at&&listed(root,"Ping").at,
		"the bus serves every introspection method");
	check(missing_method("/kernel/ipcbus","List")&&missing_method("/kernel/ipcbus","ListPage")&&
		missing_method("/kernel/ipcbus","Properties")&&missing_method("/kernel/ipcbus","Ping"),
		"the kernel path no longer serves introspection");
	check(!ipcbus_kconn_call(NULL,"/kernel/ipcbus","Stats",NULL,0,reply,sizeof(reply),&len,&status,0)&&!status,
		"the kernel path keeps Stats");
	check(!ipcbus_kconn_call(NULL,"/kernel/ipcbus","Policy",NULL,0,reply,sizeof(reply),&len,&status,0)&&status>=0,
		"the kernel path keeps Policy");
}

static void test_list(void){
	// everything there is, which grows as the kernel puts more on the bus
	static uint64_t reply[1024];
	ipcbus_kchannel*ch=NULL;
	ipcbus_kmethod*m=NULL;
	ipcbus_kproperty*p=NULL;
	ipcbus_kpublication*pub=NULL;
	ipcbus_view root,one;
	unsigned calls=0;
	const void*data;
	size_t len=0;
	int64_t kind=0,pid=-1;
	int status;
	if(!check(!ipcbus_kchannel_create(SUB,"L1",&ch)&&!ipcbus_kmethod_create(SUB,"L2",echo,&calls,&m),"make names to list"))goto out;
	data=value_string("a channel",&len);
	check(!ipcbus_kchannel_describe(ch,data,len),"describe one");
	status=list_under(SUB,reply,sizeof(reply),&len);
	root=ipcbus_view_root(reply,len,NULL);
	check(status==2&&ipcbus_view_count(root)==2,"List finds what is under a prefix");
	one=listed(root,"L1");
	check(ipcbus_view_int(ipcbus_view_get(one,"kind"),&kind)&&kind==IPCBUS_OBJ_CHANNEL&&
		ipcbus_view_int(ipcbus_view_get(one,"pid"),&pid)&&!pid&&is_string(ipcbus_view_get(one,"path"),SUB)&&
		is_string(ipcbus_view_get(one,"description"),"a channel"),"with its kind, owner and description");
	one=listed(root,"L2");
	check(ipcbus_view_int(ipcbus_view_get(one,"kind"),&kind)&&kind==IPCBUS_OBJ_METHOD&&
		!ipcbus_view_get(one,"description").at,"and none for one that has none");
	check(root_pages(),"paged listing covers / including the kernel's own methods");
	pub=ipcbus_kpublication_new(NULL,NULL);
	check(pub&&!ipcbus_kpublication_property(pub,SUB,"Peer",0,
		peer_property_read,NULL,&p)&&!ipcbus_kproperty_set_peer_bus(p,UINT64_C(0x1234)),
		"delegate a property to a peer bus");
	ipcbus_kpublication_open(pub);
	status=list_under(SUB,reply,sizeof(reply),&len);
	root=ipcbus_view_root(reply,len,NULL);
	check(status==3&&listed(root,"Peer").at,
		"kernel List retains peer-delegated properties");
	check(list_under("not a path",reply,sizeof(reply),&len)==-EINVAL,"a prefix that is not a path is refused");
	if(p){ipcbus_kproperty_destroy(p);p=NULL;}
	if(pub){ipcbus_kpublication_put(pub);pub=NULL;}
	check(!ipcbus_kchannel_describe(ch,NULL,0)&&list_under(SUB,reply,sizeof(reply),&len)==2&&
		!ipcbus_view_get(listed(ipcbus_view_root(reply,len,NULL),"L1"),"description").at,"a description can be taken away");
	out:
	if(ch)ipcbus_kchannel_destroy(ch);
	if(m)ipcbus_kmethod_destroy(m);
	if(p)ipcbus_kproperty_destroy(p);
	if(pub)ipcbus_kpublication_put(pub);
	check(!list_under(SUB,reply,sizeof(reply),&len)&&!ipcbus_view_count(ipcbus_view_root(reply,len,NULL)),"names gone are not listed");
}

// several properties written at once, and read together
static void test_many(void){
	static uint64_t reply[64];
	struct ipcbus_recv_ent e[8];
	ipcbus_kproperty*p[2]={0};
	ipcbus_kconn*c=NULL;
	ipcbus_ksub*w=NULL;
	uint64_t one[2],two[2];
	const void*data[2]={one,two};
	size_t len[2],rlen=0,n;
	ipcbus_view root;
	int64_t a=0,b=0;
	int status=0;
	ipcbus_writer_reset(&tw);
	ipcbus_write_int(&tw,1);
	memcpy(one,finish(&len[0]),len[0]);
	ipcbus_writer_reset(&tw);
	ipcbus_write_int(&tw,2);
	memcpy(two,finish(&len[1]),len[1]);
	if(!check(!ipcbus_kproperty_create(SUB,"A",0,NULL,0,NULL,NULL,&p[0])&&
		!ipcbus_kproperty_create(SUB,"B",0,NULL,0,NULL,NULL,&p[1])&&!ipcbus_kconn_create(0,&c)&&
		!ipcbus_kconn_subscribe_ex(c,SUB,NULL,IPCBUS_REG_PREFIX|IPCBUS_REG_PROPERTY,1,&w),"make two properties and watch them"))goto out;
	check(!ipcbus_kproperty_set_many(p,data,len,2),"write both at once");
	n=take(c,e);
	check(n==2&&msg_is(c,&e[0],IPCBUS_MSG_CHANGED,1,NULL,0,0)&&msg_is(c,&e[1],IPCBUS_MSG_CHANGED,1,NULL,0,0)&&
		(ipcbus_kconn_msg(c,e[0].off)->flags&IPCBUS_MSGF_MORE)&&!(ipcbus_kconn_msg(c,e[1].off)->flags&IPCBUS_MSGF_MORE),
		"a watcher by prefix sees both, all but the last marked as having more");
	release_all(c,e,n);
	ipcbus_writer_reset(&tw);
	ipcbus_write_map_begin(&tw);
	ipcbus_write_key(&tw,"path");
	ipcbus_write_string(&tw,SUB);
	ipcbus_write_map_end(&tw);
	{
		size_t qlen;
		const void*q=finish(&qlen);
		check(!ipcbus_kconn_call(NULL,"/bus","Properties",q,qlen,reply,sizeof(reply),&rlen,&status,0)&&status==2&&
			(root=ipcbus_view_root(reply,rlen,NULL)).at&&ipcbus_view_int(ipcbus_view_get(root,"A"),&a)&&a==1&&
			ipcbus_view_int(ipcbus_view_get(root,"B"),&b)&&b==2,"Properties reads every property at a path");
	}
	{
		ipcbus_kproperty*twice[2]={p[0],p[0]};
		check(ipcbus_kproperty_set_many(twice,data,len,2)==EINVAL,"one property cannot be written twice at once");
	}
	out:
	if(w)ipcbus_ksub_destroy(w);
	if(c)ipcbus_kconn_destroy(c);
	for(unsigned i=0;i<2;i++)if(p[i])ipcbus_kproperty_destroy(p[i]);
}

// a kernel task answering a method through a bus queue
struct server{
	ipcbus_conn*conn;
	task*thread;
	volatile bool stop;
	volatile bool silent;
	volatile uint64_t last_call;
	volatile unsigned answered;
};

static int server_main(void*arg){
	struct server*s=arg;
	struct ipcbus_recv_ent e[4];
	uint32_t release[4];
	size_t n,nrel=0;
	while(!s->stop){
		int r=ipcbus_conn_recv(s->conn,release,nrel,e,4,20,0,&n,NULL);
		nrel=0;
		if(r==EPIPE)break;
		if(r)continue;
		for(size_t i=0;i<n;i++){
			if(e[i].type!=IPCBUS_MSG_CALL)continue;
			const struct ipcbus_msg_hdr*hdr=(const void*)(s->conn->pool.base+e[i].off);
			s->last_call=hdr->call_id;
			if(!s->silent){
				// the request goes back as the answer, as it was
				ipcbus_msg msg={.data={.kptr=(const uint8_t*)hdr+hdr->payload_off,.len=hdr->payload_len}};
				if(!ipcbus_reply(s->conn,hdr->call_id,42,&msg))s->answered++;
			}
			release[nrel++]=e[i].handle;
		}
	}
	return 0;
}

static task*spawn(const char*name,runnable_t*fn,void*arg){
	task*thread=task_create_kernel_ex(name,fn,arg,TASK_PRIORITY_DEFAULT,false);
	if(!thread)return NULL;
	if(!(thread->signals=signal_state_new())||task_start(thread)){
		task_free(thread);
		return NULL;
	}
	return thread;
}

/* The caller's stack owns each fixture until its worker has been joined. */
static bool reap(task*thread,int*code){
	return !selftest_task_join(thread,code);
}

#define MAP_HANDOVER_UNIT "ipcbus-map-race"

typedef struct map_handover_worker{
	struct map_handover*race;
	unsigned index;
}map_handover_worker;

typedef struct map_handover{
	ipcbus_conn*conn;
	file bus;
	mm_struct*mm[2];
	completion ready[2],done[2],start;
	int result[2];
}map_handover;

static int map_handover_thread(void*arg){
	map_handover_worker*worker=arg;
	map_handover*race=worker->race;
	task*self=task_current();
	uid_t id=1001+worker->index;
	self->uid=self->euid=self->suid=id;
	self->gid=self->egid=self->sgid=id;
	self->ngroups=0;
	self->cap_effective=0;
	self->cap_permitted=0;
	self->aux_role=AUX_ROLE_SERVICE;
	strlcpy(self->aux_role_unit,MAP_HANDOVER_UNIT,sizeof(self->aux_role_unit));
	self->aux_service_grants=0;
	complete(&race->ready[worker->index]);
	if(!wait_for_completion_timeout(&race->start,selftest_wait_budget()))
		race->result[worker->index]=race->conn->pool.size?ipcbus_bus_ops.map_user(
			&race->bus,race->mm[worker->index],
			0x56000000U+(uintn_t)worker->index*2*PAGE_SIZE,0,PAGE_SIZE,
			VM_READ,VM_SHARED):ENOMEM;
	else race->result[worker->index]=ETIMEDOUT;
	if(!race->result[worker->index])
		mm_unmap_area(race->mm[worker->index],
			0x56000000U+(uintn_t)worker->index*2*PAGE_SIZE,PAGE_SIZE);
	complete(&race->done[worker->index]);
	return 0;
}

/* A first mapping by a task the path is not leased to: refused, with the ceiling left to the service. */
static void map_handover_refused(map_handover*race,uint8_t role,const char*unit,const char*text){
	task*self=task_current();
	perm_cred before;
	const uintn_t address=0x56000000U;
	memcpy(&before,&race->conn->ceiling,sizeof(before));
	self->aux_role=role;
	strlcpy(self->aux_role_unit,unit,sizeof(self->aux_role_unit));
	int r=ipcbus_bus_ops.map_user(&race->bus,race->mm[0],address,0,PAGE_SIZE,VM_READ,VM_SHARED);
	if(!r)mm_unmap_area(race->mm[0],address,PAGE_SIZE);
	check(r==EACCES&&race->conn->ceiling_pending&&
		!memcmp(&before,&race->conn->ceiling,sizeof(before)),text);
}

static void test_first_map_handover_race(void){
	static const char path[]="/ktest/ipcbus-map-race";
	map_handover race={0};
	map_handover_worker workers[2];
	task*threads[2]={0},*self=task_current();
	ipcbus_conn*manager=NULL,*lease=NULL;
	uint64_t generation=0;
	uint8_t role=self->aux_role;
	char unit[sizeof(self->aux_role_unit)];
	int error=0,codes[2]={0};
	bool started[2]={0};
	strlcpy(unit,self->aux_role_unit,sizeof(unit));
	manager=ipcbus_conn_new(0,true,&error);
	lease=ipcbus_conn_new(0,true,&error);
	if(!check(manager&&lease,"create the manager and lease of the first-map race"))goto out;
	if(!check((race.conn=ipcbus_conn_new(0,false,&error))!=NULL,
		"create a user bus for the first-map race"))goto out;
	race.bus=(file){.ops=&ipcbus_bus_ops,.private=race.conn};
	for(unsigned i=0;i<2;i++){
		race.mm[i]=mm_new();
		completion_init(&race.ready[i],i?"map-race-ready-1":"map-race-ready-0");
		completion_init(&race.done[i],i?"map-race-done-1":"map-race-done-0");
	}
	completion_init(&race.start,"map-race-start");
	if(!check(race.mm[0]&&race.mm[1],"allocate address spaces for the first-map race"))goto out;
	self->aux_role=AUX_ROLE_MANAGER;
	if(!check(!ipcbus_path_reserve(manager,path,MAP_HANDOVER_UNIT,&generation)&&
		!ipcbus_path_bind(manager,race.conn,path,lease->id,generation)&&
		race.conn->ceiling_pending,"lease a path to the first-map race service"))goto out;
	map_handover_refused(&race,AUX_ROLE_NONE,"","a task without the lease cannot map the pool first");
	map_handover_refused(&race,AUX_ROLE_SERVICE,"other","another service cannot map the pool first");
	for(unsigned i=0;i<2;i++){
		workers[i]=(map_handover_worker){.race=&race,.index=i};
		threads[i]=spawn(i?"ipcbus-map-race-1":"ipcbus-map-race-0",
			map_handover_thread,&workers[i]);
		started[i]=threads[i]!=NULL;
	}
	check(started[0]&&started[1],"start both first-map race workers");
	for(unsigned i=0;i<2;i++)if(started[i])
		check(!wait_for_completion_timeout(&race.ready[i],selftest_wait_budget()),
			"first-map race worker reaches the handover barrier");
	complete_all(&race.start);
	for(unsigned i=0;i<2;i++)if(started[i])
		check(!wait_for_completion_timeout(&race.done[i],selftest_wait_budget()),
			"first-map race worker completes");
	for(unsigned i=0;i<2;i++)if(started[i])reap(threads[i],&codes[i]);
	check((race.result[0]==0)^(race.result[1]==0)&&
		((race.result[0]==0&&race.result[1]==EACCES)||
		 (race.result[1]==0&&race.result[0]==EACCES)),
		"only one concurrent first mmap adopts the pending ceiling");
	check(!race.conn->ceiling_pending&&
		(race.conn->ceiling.uid==1001||race.conn->ceiling.uid==1002),
		"the first mmap publishes one complete credential ceiling");
out:
	for(unsigned i=0;i<2;i++)if(threads[i]&&!started[i])task_free(threads[i]);
	for(unsigned i=0;i<2;i++)if(race.mm[i])mm_unref(race.mm[i]);
	if(race.conn){
		ipcbus_conn_shutdown(race.conn);
		ipcbus_conn_put(race.conn);
	}
	/* Closing the manager gives its reservation back. */
	if(manager){ipcbus_conn_shutdown(manager);ipcbus_conn_put(manager);}
	if(lease){ipcbus_conn_shutdown(lease);ipcbus_conn_put(lease);}
	self->aux_role=role;
	strlcpy(self->aux_role_unit,unit,sizeof(self->aux_role_unit));
}

typedef struct recv_release_race{
	ipcbus_conn*conn;
	uint32_t release_handle;
	struct ipcbus_recv_ent reader_ent;
	completion reader_started,reader_done,release_done;
	size_t reader_count;
	int reader_result,release_result;
}recv_release_race;

static int recv_release_reader(void*arg){
	recv_release_race*r=arg;
	complete(&r->reader_started);
	r->reader_result=ipcbus_conn_recv(r->conn,NULL,0,&r->reader_ent,1,-1,0,
		&r->reader_count,NULL);
	complete(&r->reader_done);
	return 0;
}

static int recv_release_worker(void*arg){
	recv_release_race*r=arg;
	size_t count=0;
	r->release_result=ipcbus_conn_recv(r->conn,&r->release_handle,1,NULL,0,0,0,
		&count,NULL);
	complete(&r->release_done);
	return 0;
}

static void test_recv_release_progress(void){
	recv_release_race race={0};
	ipcbus_kchannel*channel=NULL;
	ipcbus_ksub*sub=NULL;
	ipcbus_kconn*conn=NULL;
	task*reader=NULL,*releaser=NULL;
	struct ipcbus_recv_ent ent;
	const void*data;
	size_t len,n=0;
	uint32_t handle=0;
	bool held=false;
	int r;
	completion_init(&race.reader_started,"recv-release-reader-started");
	completion_init(&race.reader_done,"recv-release-reader-done");
	completion_init(&race.release_done,"recv-release-done");
	if(!check(!ipcbus_kconn_create(0,&conn),"create the receive-release bus"))goto out;
	race.conn=conn;
	if(!check(!ipcbus_kchannel_create(PATH,"ReleaseRace",&channel),
		"create the receive-release channel"))goto out;
	if(!check(!ipcbus_kconn_subscribe(conn,PATH,"ReleaseRace",1,&sub),
		"subscribe the receive-release bus"))goto out;
	r=ipcbus_conn_recv(conn,NULL,0,&ent,1,0,0,&n,NULL);
	if(!check(!r&&n==1&&ent.type==IPCBUS_MSG_UP,
		"consume the receive-release subscription announcement"))goto out;
	data=value_int(1,&len);
	if(!check(!ipcbus_kchannel_send(channel,data,len),
		"queue a descriptor to release"))goto out;
	n=0;
	r=ipcbus_conn_recv(conn,NULL,0,&ent,1,0,0,&n,NULL);
	if(!check(!r&&n==1&&ent.type==IPCBUS_MSG_EVENT,
		"receive a descriptor for the release race"))goto out;
	race.release_handle=ent.handle;
	held=true;
	reader=spawn("ipcbus-recv-release-reader",recv_release_reader,&race);
	if(!check(reader&&!selftest_wait_completion(&race.reader_started),
		"start the blocking receiver"))goto out;
	for(unsigned i=0;i<100;i++)
		task_yield();
	releaser=spawn("ipcbus-recv-release-worker",recv_release_worker,&race);
	check(releaser!=NULL,"start the release-only receiver");
	check(!wait_for_completion_timeout(&race.release_done,selftest_wait_budget()),
		"release-only receive completes while another receive waits");
	data=value_int(2,&len);
	check(!ipcbus_kchannel_send(channel,data,len),
		"queue a message to wake the blocked receiver");
	check(!selftest_wait_completion(&race.reader_done)&&!race.reader_result&&
		race.reader_count==1,"the blocked receiver wakes after the release");
	if(race.reader_result==0&&race.reader_count&&race.reader_ent.off!=IPCBUS_OFF_NONE){
		handle=race.reader_ent.handle;
		(void)ipcbus_conn_recv(conn,&handle,1,NULL,0,0,0,&n,NULL);
	}
	held=false;
	out:
	if(reader)reap(reader,NULL);
	if(releaser)reap(releaser,NULL);
	if(held)(void)ipcbus_conn_recv(conn,&race.release_handle,1,NULL,0,0,0,&n,NULL);
	if(sub)ipcbus_ksub_destroy(sub);
	if(channel)ipcbus_kchannel_destroy(channel);
	if(conn)ipcbus_kconn_destroy(conn);
}

#ifdef CONFIG_FULL_SELFTEST
typedef struct recv_shutdown_race{
	ipcbus_conn*conn;
	completion checked,release,shutdown_done,recv_done;
	unsigned phase;
	struct ipcbus_recv_ent ent;
	size_t count;
	int recv_result;
}recv_shutdown_race;

static recv_shutdown_race*active_recv_shutdown_race;

static void recv_shutdown_hook(ipcbus_conn*conn,unsigned phase){
	recv_shutdown_race*r=__atomic_load_n(&active_recv_shutdown_race,__ATOMIC_ACQUIRE);
	if(!r||r->conn!=conn||phase!=r->phase)return;
	complete(&r->checked);
	(void)wait_for_completion(&r->release);
}

static int recv_shutdown_reader(void*arg){
	recv_shutdown_race*r=arg;
	ipcbus_recv_batch batch={0};
	r->recv_result=ipcbus_conn_recv(r->conn,NULL,0,&r->ent,1,-1,0,
		&r->count,&batch);
	if(!r->recv_result&&r->count){
		ipcbus_conn_recv_finish(&batch,false);
		r->count=0;
	}
	complete(&r->recv_done);
	return 0;
}

static int recv_shutdown_closer(void*arg){
	recv_shutdown_race*r=arg;
	ipcbus_conn_shutdown(r->conn);
	complete(&r->shutdown_done);
	return 0;
}

static void test_recv_shutdown_race_window(unsigned phase){
	recv_shutdown_race r={0};
	ipcbus_kchannel*channel=NULL;
	ipcbus_ksub*sub=NULL;
	ipcbus_conn*conn=NULL;
	task*reader=NULL,*closer=NULL;
	struct ipcbus_recv_ent ent;
	const void*data;
	size_t len,n=0;
	struct ipcbus_info info;
	int error=0;
	completion_init(&r.checked,"recv-shutdown-checked");
	completion_init(&r.release,"recv-shutdown-release");
	completion_init(&r.shutdown_done,"recv-shutdown-done");
	completion_init(&r.recv_done,"recv-shutdown-recv-done");
	r.phase=phase;
	if(!check((conn=ipcbus_conn_new(0,true,&error))!=NULL,
		"create the receive shutdown race bus"))goto out;
	r.conn=conn;
	if(!check(!ipcbus_kchannel_create(PATH,"ShutdownRace",&channel),
		"create the receive shutdown race channel"))goto out;
	if(!check(!ipcbus_sub_create(conn,NULL,IPCBUS_KIND_CHANNEL,PATH,
		"ShutdownRace",1,&sub),"subscribe the receive shutdown race bus"))goto out;
	if(!check(!ipcbus_conn_recv(conn,NULL,0,&ent,1,0,0,&n,NULL)&&n==1,
		"consume the receive shutdown subscription notice"))goto out;
	(void)ipcbus_conn_recv(conn,&ent.handle,1,NULL,0,0,0,&n,NULL);
	data=value_int(1,&len);
	if(!check(!ipcbus_channel_send(channel,&(ipcbus_msg){
		.type=IPCBUS_MSG_EVENT,.data={.kptr=data,.len=len}}),
		"queue a descriptor for the receive shutdown race"))goto out;
	__atomic_store_n(&active_recv_shutdown_race,&r,__ATOMIC_RELEASE);
	ipcbus_conn_recv_test_hook=recv_shutdown_hook;
	reader=spawn("ipcbus-recv-shutdown-reader",recv_shutdown_reader,&r);
	if(!check(reader&&!wait_for_completion_timeout(&r.checked,selftest_wait_budget()),
		phase==1?"receiver reaches the unlocked CHECK window":"receiver reaches the RECV window"))goto out;
	closer=spawn("ipcbus-recv-shutdown-closer",recv_shutdown_closer,&r);
	check(closer&&!wait_for_completion_timeout(&r.shutdown_done,selftest_wait_budget()),
		"shutdown completes its bounded wait while receive is held");
	complete(&r.release);
	check(reader&&!wait_for_completion_timeout(&r.recv_done,selftest_wait_budget()),
		"receiver leaves the CHECK window after shutdown");
	if(reader)reap(reader,NULL),reader=NULL;
	if(closer)reap(closer,NULL),closer=NULL;
	ipcbus_conn_info(conn,&info);
	check(!r.recv_result&&!r.count&&!info.pool_used&&!info.slots_used,
		phase==1?"concurrent shutdown discards the CHECK descriptor exactly once":
		"concurrent shutdown releases the RECV descriptor exactly once");
out:
	complete(&r.release);
	ipcbus_conn_recv_test_hook=NULL;
	__atomic_store_n(&active_recv_shutdown_race,NULL,__ATOMIC_RELEASE);
	if(reader)reap(reader,NULL);
	if(closer)reap(closer,NULL);
	if(sub)ipcbus_sub_destroy(sub);
	if(channel)ipcbus_kchannel_destroy(channel);
	if(conn)ipcbus_kconn_destroy(conn);
}

static void test_recv_shutdown_race(void){
	test_recv_shutdown_race_window(1);
	test_recv_shutdown_race_window(2);
}
#endif

typedef struct reviewed_lock_stress{
	ipcbus_conn*server;
	ipcbus_property*property;
	completion writer_ready,reader_ready,writer_done,reader_done;
	volatile bool writer_ready_done,reader_ready_done;
	volatile bool stop;
	volatile int error;
	volatile unsigned int commits, sends, subscribes, listens;
	perm_cred cred;
}reviewed_lock_stress;

static int reviewed_lock_writer(void*arg){
	reviewed_lock_stress*s=arg;
	ipcbus_pending*pending=NULL;
	ipcbus_recv_batch batch={0};
	ipcbus_msg request={0};
	ipcbus_sender who={0};
	struct ipcbus_recv_ent ent[1];
	const void*data;
	size_t len,n=0;
	uint64_t version;
	int32_t status;
	int r;
	bool received=false,forgot=false;
	r=0;

	pending=ipcbus_pending_new(NULL,s->property->review,false);
	request.about=s->property->entry;
	data=value_int(0,&len);
	request.data=(ipcbus_src){.kptr=data,.len=len};
	request.who=who;
	if(!pending||(r=ipcbus_call_start(pending,&request)))goto out;
	r=ipcbus_conn_recv(s->server,NULL,0,ent,1,0,0,&n,&batch);
	received=!r&&n==1&&ent[0].type==IPCBUS_MSG_SET;
	if(!received){if(!r)ipcbus_conn_recv_finish(&batch,false);if(!r)r=EIO;goto out;}
	ipcbus_conn_recv_finish(&batch,false);
	s->writer_ready_done=true;
	complete(&s->writer_ready);
	for(unsigned i=0;i<2000&&!__atomic_load_n(&s->stop,__ATOMIC_ACQUIRE);i++){
		data=value_int((int64_t)i+1,&len);
		ipcbus_src src={.kptr=data,.len=len};
		ipcbus_pvalue*value;
		if((r=ipcbus_pvalue_new(&src,&who,&value)))break;
		r=ipcbus_property_write(s->property,value,true,&s->cred,NULL,0,
			&status,&version);
		if(r)break;
		s->commits++;
		task_yield();
	}

out:
	if(r)s->error=r;
	if(!s->writer_ready_done){
		s->writer_ready_done=true;
		complete(&s->writer_ready);
	}
	if(received){
		spinlock_lock(&s->server->lock);
		forgot=ipcbus_pending_forget_locked(pending);
		spinlock_unlock(&s->server->lock);
	}
	if(forgot)ipcbus_pending_put(pending);
	if(pending)ipcbus_pending_put(pending);
	s->stop=true;
	complete(&s->writer_done);
	return 0;
}

static int reviewed_lock_reader(void*arg){
	reviewed_lock_stress*s=arg;
	task*self=task_current();
	mm_struct*mm=NULL,*saved=self?self->mm:NULL;
	ipcbus_conn*conn=NULL;
	ipcbus_sub*sub=NULL;
	ipcbus_msg msg={.type=IPCBUS_MSG_CHANGED};
	int r=0,error=0;
	if(!self){s->error=ESRCH;goto out;}
	if(!(mm=mm_new())){s->error=ENOMEM;goto out;}
	self->mm=mm;
	conn=ipcbus_conn_new(0,false,&r);
	if(!conn)goto out;
	r=ipcbus_sub_create(conn,NULL,IPCBUS_KIND_PROPERTY,
		"/ktest/review-stress","Value",1,&sub);
	if(r)goto out;
	s->reader_ready_done=true;
	complete(&s->reader_ready);
	for(unsigned i=0;i<2000&&!__atomic_load_n(&s->stop,__ATOMIC_ACQUIRE);i++){
		ipcbus_sub *round_sub = NULL;
		error=ipcbus_entry_send(s->property->entry,&msg,0,NULL);
		if(error)break;
		error = ipcbus_sub_create(conn, NULL, IPCBUS_KIND_PROPERTY,
			"/ktest/review-stress", "Value", i + 2, &round_sub);
		if (round_sub)
			ipcbus_sub_destroy(round_sub);
		if (error || !ipcbus_entry_listening(s->property->entry)) {
			if (!error)
				error = EACCES;
			break;
		}
		s->sends++;
		s->subscribes++;
		s->listens++;
		task_yield();
	}
	if(error)s->error=error;
out:
	if(r&&!s->error)s->error=r;
	if(!s->reader_ready_done){
		s->reader_ready_done=true;
		complete(&s->reader_ready);
	}
	if(sub)ipcbus_sub_destroy(sub);
	if(conn){ipcbus_conn_shutdown(conn);ipcbus_conn_put(conn);}
	if(self)self->mm=saved;
	if(mm)mm_unref(mm);
	complete(&s->reader_done);
	return 0;
}

static void test_reviewed_lock_order(void){
	reviewed_lock_stress s={0};
	task*writer=NULL,*reader=NULL;
	task*self=task_current();
	mm_struct*mm=NULL,*saved=self?self->mm:NULL;
	ipcbus_pvalue*value=NULL;
	ipcbus_src src={0};
	ipcbus_sender who={0};
	const void*data;
	size_t len;
	int r;
	int writer_code,reader_code;

	completion_init(&s.writer_ready,"review-lock-writer-ready");
	completion_init(&s.reader_ready,"review-lock-reader-ready");
	completion_init(&s.writer_done,"review-lock-writer-done");
	completion_init(&s.reader_done,"review-lock-reader-done");
	if(!check(self&&(mm=mm_new())!=NULL,"prepare reviewed lock stress"))goto out;
	self->mm=mm;
	perm_cred_current(&s.cred);
	s.cred.caps|=UINT64_C(1)<<NS_CAP_FOWNER;
	if(!check((s.server=ipcbus_conn_new(0,false,&r))!=NULL,
		"create the reviewed stress owner connection"))goto out;
	data=value_int(0,&len);
	src=(ipcbus_src){.kptr=data,.len=len};
	if(!check(!ipcbus_pvalue_new(&src,&who,&value),
		"make the reviewed stress value"))goto out;
	r=ipcbus_property_create(s.server,NULL,"/ktest/review-stress","Value",1,
		IPCBUS_PROP_REVIEW|IPCBUS_PROP_CAP(NS_CAP_FOWNER),0666,value,
		NULL,NULL,&s.property);
	value=NULL;
	if(!check(!r,"create the reviewed stress property"))goto out;
	writer=spawn("ipcbus-review-writer",reviewed_lock_writer,&s);
	reader=spawn("ipcbus-review-reader",reviewed_lock_reader,&s);
	if(!check(writer&&reader,"start reviewed lock stress tasks"))goto out;
	check(!selftest_wait_completion(&s.writer_ready),
		"reviewed writer dispatches its request");
	check(!selftest_wait_completion(&s.reader_ready),
		"reviewed reader subscribes while the writer runs");
	check(!selftest_wait_completion(&s.writer_done),
		"reviewed commits finish under concurrent sends");
	__atomic_store_n(&s.stop,true,__ATOMIC_RELEASE);
	check(!selftest_wait_completion(&s.reader_done),
		"reviewed sends finish after the writer");
	check(!s.error && s.commits && s.sends && s.subscribes && s.listens,
		"reviewed property commit, subscribe, listening and entry send make progress on SMP");

out:
	__atomic_store_n(&s.stop,true,__ATOMIC_RELEASE);
	if(writer)reap(writer,&writer_code);
	if(reader)reap(reader,&reader_code);
	if(s.property)ipcbus_property_destroy(s.property);
	if(s.server){ipcbus_conn_shutdown(s.server);ipcbus_conn_put(s.server);}
	if(value)ipcbus_pvalue_put(value);
	if(self)self->mm=saved;
	if(mm)mm_unref(mm);
}

struct caller{
	int result;
	volatile bool done;
};

static int caller_main(void*arg){
	// a NULL request, written by hand: the test's writer is not this task's
	static const uint64_t request=IPCBUS_TYPE_NULL;
	struct caller*c=arg;
	uint64_t reply[4];
	size_t len;
	int status;
	c->result=selftest_wait_call(NULL,PATH,"Queued",&request,sizeof(request),reply,sizeof(reply),&len,&status,0);
	c->done=true;
	return 0;
}

static bool wait_call(struct server*s,uint64_t after){
	selftest_wait_while_state(s->last_call==after,
		"last_call=%llu after=%llu stop=%u",(unsigned long long)s->last_call,
		(unsigned long long)after,s->stop){
		task_msleep(1);
	}
	return true;
}

static void test_queued(void){
	struct server s={0};
	struct caller c={0};
	ipcbus_msg late={0};
	ipcbus_method*m=NULL;
	task*caller=NULL;
	uint64_t reply[8];
	const void*data;
	size_t len=0,reply_len=0;
	uint64_t seen;
	int status=0,r=0,code;
	if(!check((s.conn=ipcbus_conn_new(0,true,&r))!=NULL,"create the server's connection"))return;
	if(!check(!ipcbus_method_create(s.conn,NULL,PATH,"Queued",99,0,IPCBUS_MODE_DEFAULT,0,NULL,NULL,&m),"serve a method from a queue"))goto out;
	if(!check((s.thread=spawn("ipcbus-server",server_main,&s))!=NULL,"start the server task"))goto out;
	data=value_string("ping",&len);
	check(!selftest_wait_call(NULL,PATH,"Queued",data,len,reply,sizeof(reply),&reply_len,&status,0)&&
		status==42&&is_string(ipcbus_view_root(reply,reply_len,NULL),"ping"),"a queued call is answered by another task");
	// an answer that comes too late finds nobody
	s.silent=true;
	seen=s.last_call;
	data=value_string("late",&len);
	check(ipcbus_kconn_call(NULL,PATH,"Queued",data,len,reply,sizeof(reply),&reply_len,&status,50)==ETIMEDOUT,
		"a call nobody answers times out");
	wait_call(&s,seen);
	check(ipcbus_reply(s.conn,s.last_call,0,&late)==ENOENT,"the late answer is refused");
	// a signal ends a waiting call
	seen=s.last_call;
	if(check((caller=spawn("ipcbus-caller",caller_main,&c))!=NULL,"start a caller to interrupt")){
		check(wait_call(&s,seen),"the server has the call");
		signal_send(caller,SIGUSR1,SI_KERNEL,0);
		check(reap(caller,&code)&&c.result==EINTR,"a signal interrupts a waiting call");
	}
	// the server going away fails what it holds
	c=(struct caller){0};
	seen=s.last_call;
	if(check((caller=spawn("ipcbus-caller",caller_main,&c))!=NULL,"start a caller the server abandons")){
		check(wait_call(&s,seen),"the server has the call");
		s.stop=true;
		reap(s.thread,&code);
		s.thread=NULL;
		ipcbus_method_destroy(m);
		m=NULL;
		ipcbus_conn_shutdown(s.conn);
		check(reap(caller,&code)&&c.result==ECONNRESET,"a call the server never answers fails when it goes");
	}
	out:
	s.stop=true;
	if(s.thread)reap(s.thread,&code);
	if(m)ipcbus_method_destroy(m);
	ipcbus_conn_shutdown(s.conn);
	ipcbus_conn_put(s.conn);
}

typedef struct call_wait_test{
	ipcbus_kconn*conn;
	completion entered,done;
	wait_queue finished;
	bool ready;
	int result,status;
}call_wait_test;

static bool call_wait_ready(void*priv){
	call_wait_test*w=priv;
	return __atomic_load_n(&w->ready,__ATOMIC_ACQUIRE);
}

static int call_wait_method(ipcbus_kcall*call,void*priv){
	call_wait_test*w=priv;
	complete(&w->entered);
	return -ipcbus_kcall_wait(call,&w->finished,call_wait_ready,w);
}

static int call_wait_thread(void*priv){
	call_wait_test*w=priv;
	static const uint64_t request=IPCBUS_TYPE_NULL;
	uint64_t reply[4];
	size_t len;
	w->result=ipcbus_kconn_call(w->conn,PATH,"Wait",&request,sizeof(request),
		reply,sizeof(reply),&len,&w->status,0);
	complete(&w->done);
	return 0;
}

static void test_kcall_wait(void){
	for(unsigned i=0;i<40;i++){
		call_wait_test w={.finished=wait_queue_initiator("kcall-finished")};
		ipcbus_kmethod*method=NULL;
		file*bus=NULL;
		task*thread=NULL;
		unsigned mode=i%5;
		completion_init(&w.entered,"kcall-entered");
		completion_init(&w.done,"kcall-done");
		if(!check(!ipcbus_kconn_create(0,&w.conn),"create a handoff waiter connection"))return;
		if(!check(!ipcbus_kmethod_create(PATH,"Wait",call_wait_method,&w,&method),"publish a handoff wait method"))goto done;
		if(mode==3){
			if(!check((bus=file_new())!=NULL,"create a bus file with an active operation"))goto done;
			bus->ops=&ipcbus_bus_ops;
			bus->private=ipcbus_conn_get(w.conn);
			file_fd_ref(bus);file_fd_ref(bus);
		}
		thread=spawn("kcall-wait",call_wait_thread,&w);
		if(!check(thread&&!selftest_wait_completion(&w.entered),"kernel method enters its wait"))goto done;
		if(mode==0||mode==4){
			__atomic_store_n(&w.ready,true,__ATOMIC_RELEASE);
			wait_queue_wake_all(&w.finished);
		}
		if(mode==1||mode==4)ipcbus_conn_shutdown(w.conn);
		if(mode==2)signal_send(thread,SIGKILL,SI_KERNEL,0);
		if(mode==3){
			file_fd_unref(bus);
			check(!w.conn->closed,"another bus descriptor keeps the connection alive");
			file_fd_unref(bus);
			check(w.conn->closed,"last bus descriptor shuts down despite an active operation");
		}
		check(!selftest_wait_completion(&w.done),"completion, close or SIGKILL wakes the handoff waiter");
		if(mode==0)check(!w.result&&!w.status,"normal completion returns successfully");
		else if(mode==4)check(!w.result&&(!w.status||w.status==-ECANCELED),"completion racing disconnect has a terminal result");
		else check(!w.result&&w.status==-ECANCELED,"a disconnected or killed caller cancels its wait");
done:
		ipcbus_conn_shutdown(w.conn);
		__atomic_store_n(&w.ready,true,__ATOMIC_RELEASE);
		wait_queue_wake_all(&w.finished);
		if(thread)reap(thread,NULL);
		if(method)ipcbus_kmethod_destroy(method);
		file_unref(bus);
		ipcbus_kconn_destroy(w.conn);
	}
}

typedef struct read_race{
	completion getter,finish,expired,late,release_expired,release_late;
}read_race;

typedef struct read_client{completion done;int result;int64_t value;}read_client;

static int race_getter(ipcbus_writer*w,const ipcbus_kread*read,void*data){
	read_race*r=data;
	(void)read;
	complete(&r->getter);
	wait_for_completion(&r->finish);
	return ipcbus_write_int(w,42);
}

static void race_wait(int error,void*data){
	read_race*r=data;
	if(error==ETIMEDOUT){complete(&r->expired);wait_for_completion(&r->release_expired);}
	else if(!error){complete(&r->late);wait_for_completion(&r->release_late);}
}

static int race_reader(void*data){
	read_client*c=data;
	uint64_t value[8];
	size_t len=0;
	c->result=ipcbus_kproperty_get(PATH,"SharedRead",value,sizeof(value),&len,NULL);
	if(!c->result&&!ipcbus_view_int(ipcbus_view_root(value,len,NULL),&c->value))c->result=EINVAL;
	complete(&c->done);
	return 0;
}

static void test_read_completion(void){
	read_race r={0};
	read_client a={0},b={0};
	ipcbus_kproperty*property=NULL;
	task*first=NULL,*second=NULL;
	completion_init(&r.getter,"shared-getter");completion_init(&r.finish,"shared-finish");
	completion_init(&r.expired,"shared-expired");completion_init(&r.late,"shared-late");
	completion_init(&r.release_expired,"shared-release-expired");completion_init(&r.release_late,"shared-release-late");
	completion_init(&a.done,"shared-first-done");completion_init(&b.done,"shared-second-done");
	if(!check(!ipcbus_kproperty_create_lazy(PATH,"SharedRead",IPCBUS_PROP_READONLY,0444,NULL,race_getter,&r,&property),
		"create a shared getter completion race"))return;
	property->test_read_wait=race_wait;property->test_read_data=&r;
	property->test_read_timeout_ms=1;
	first=spawn("shared-first",race_reader,&a);
	if(!check(first&&!selftest_wait_completion(&r.getter),"first reader enters the shared getter"))goto done;
	if(!check(!selftest_wait_completion(&r.expired),"first deadline expires before the getter completes"))goto done;
	__atomic_store_n(&property->test_read_timeout_ms,selftest_wait_budget(),__ATOMIC_RELEASE);
	second=spawn("shared-second",race_reader,&b);
	if(!check(second!=NULL,"start a second reader while the first result is held"))goto done;
	selftest_wait shared_wait=selftest_wait_begin("both shared readers queued",__FILE__,__LINE__);
	for(;;){
		spinlock_lock(&property->read_state);
		unsigned waiters=property->read_waiters;
		bool joined=waiters==2;
		spinlock_unlock(&property->read_state);
		if(joined)break;
		selftest_wait_check(&shared_wait,true,"read_waiters=%u expected=2",waiters);
		task_yield();
	}
	complete_all(&r.finish);
	if(!check(!selftest_wait_completion(&r.late),"getter succeeds before the second reader consumes its result"))goto done;
	complete_all(&r.release_expired);
	check(!selftest_wait_completion(&a.done)&&a.result==ETIMEDOUT,
		"expired reader finishes before the successful reader consumes the shared result");
	complete_all(&r.release_late);
	check(!selftest_wait_completion(&b.done)&&!b.result&&b.value==42,
		"a timely reader keeps the successful result after another deadline expires");
	check(!__atomic_load_n(&property->read_error,__ATOMIC_ACQUIRE),"expired waiter cannot mark a completed getter unavailable");
done:
	complete_all(&r.finish);complete_all(&r.release_expired);complete_all(&r.release_late);
	if(first)reap(first,NULL);
	if(second)reap(second,NULL);
	ipcbus_kproperty_destroy(property);
}

typedef struct caller_churn_state{
	ipcbus_property*property;
	uint64_t owner_bus;
	unsigned calls,rounds;
}caller_churn_state;

static int caller_churn_getter(ipcbus_writer*w,const ipcbus_kread*read,void*private){
	caller_churn_state*state=private;
	if(!read||read->bus!=state->owner_bus)return EACCES;
	state->calls++;
	return ipcbus_write_int(w,42);
}

static void caller_churn_wait(int error,void*private){
	caller_churn_state*state=private;
	if(error||state->rounds>=5)return;
	state->rounds++;
	spinlock_lock(&state->property->read_state);
	state->property->read_ctx->bus=0x200+state->rounds;
	spinlock_unlock(&state->property->read_state);
}

static void test_caller_churn(void){
	caller_churn_state state={.owner_bus=0x100};
	ipcbus_pvalue*initial=NULL;
	ipcbus_property*property=NULL;
	ipcbus_src source;
	ipcbus_sender who={0};
	ipcbus_kread owner={.bus=state.owner_bus};
	ipcbus_pvalue*value=NULL;
	size_t length;
	const void*data=value_int(0,&length);
	source=(ipcbus_src){.kptr=data,.len=length};
	if(ipcbus_pvalue_new(&source,&who,&initial))return;
	if(!check(!ipcbus_property_create_reader(PATH,"CallerChurn",IPCBUS_PROP_READONLY,0444,0,
		initial,NULL,caller_churn_getter,&state,true,&property),
		"create a per-caller getter for caller churn"))return;
	state.property=property;
	property->test_read_wait=caller_churn_wait;
	property->test_read_data=&state;
	int result=ipcbus_property_refresh(property,&value,&owner);
	check(state.calls>=6&&state.rounds>=5,
		"one caller crosses five caller-context mismatches");
	check(!result,"one caller succeeds after caller-context churn");
	spinlock_lock(&property->read_state);
	bool settled=!property->read_ctx&&!property->read_value;
	spinlock_unlock(&property->read_state);
	check(settled,"a read nobody waits for keeps neither its caller nor its result");
	ipcbus_pvalue_put(value);
	ipcbus_property_destroy(property);
}

typedef struct changed_getter_state{
	int fail;
}changed_getter_state;

static int changed_read_getter(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	changed_getter_state*s=priv;
	(void)read;
	if(s->fail){s->fail=0;return EAGAIN;}
	return ipcbus_write_int(w,42);
}

/* A CHANGED whose refreshed payload is larger than the reserved block must
 * be refused at the fill boundary, not written past the pool descriptor. */
static void test_changed_fill_bound(void){
	ipcbus_kconn*c=NULL;
	ipcbus_msg small={0},big={0};
	ipcbus_desc*d=NULL;
	uint8_t src[512];
	int r;
	memset(src,0x5A,sizeof(src));
	if(!check(!ipcbus_kconn_create(IPCBUS_POOL_MIN,&c),
		"create a pool for the fill bound"))return;
	small.type=IPCBUS_MSG_EVENT;
	small.data.kptr=src;
	small.data.len=8;
	spinlock_lock(&c->lock);
	r=ipcbus_conn_reserve_locked(c,&small,&d);
	spinlock_unlock(&c->lock);
	if(!check(!r&&d,"reserve a small message")){ipcbus_kconn_destroy(c);return;}
	big=small;
	big.data.len=sizeof(src);
	r=ipcbus_conn_fill(c,d,&big,src);
	check(r==EMSGSIZE,
		"conn_fill refuses a refreshed payload past its reserved block");
	ipcbus_conn_drop(c,d);
	ipcbus_kconn_destroy(c);
}

/* One subscriber's failing getter must not silence the whole CHANGED:
 * that subscriber hears LOST while the others still receive the change. */
static void test_changed_getter_failure(void){
	changed_getter_state st={0};
	ipcbus_kproperty*prop=NULL;
	ipcbus_kconn*c=NULL;
	ipcbus_ksub*s=NULL;
	struct ipcbus_recv_ent e[8];
	size_t n=0,len=0;
	const void*data;
	if(!check(!ipcbus_kproperty_create_lazy(PATH,"ChangedGetter",0,0444,
		NULL,changed_read_getter,&st,&prop),"create a lazy getter"))return;
	if(!check(!ipcbus_kconn_create(0,&c),"create a watcher connection"))goto out;
	if(!check(!ipcbus_kconn_watch(c,PATH,"ChangedGetter",7,&s),
		"subscribe to the lazy property"))goto out;
	(void)ipcbus_kconn_recv(c,NULL,0,e,8,0,&n);
	release_all(c,e,n);
	st.fail=1;
	data=value_int(2,&len);
	check(!ipcbus_kproperty_set(prop,data,len),"the owner writes a change");
	n=0;
	(void)selftest_wait_recv(c,NULL,0,e,8,&n);
	check(n==1&&e[0].type==IPCBUS_MSG_LOST,
		"a failing getter loses only its own subscriber's CHANGED");
	release_all(c,e,n);
out:
	if(s)ipcbus_ksub_destroy(s);
	if(c)ipcbus_kconn_destroy(c);
	ipcbus_kproperty_destroy(prop);
}

static size_t scoped_notices(ipcbus_conn*c,unsigned type){
	struct ipcbus_recv_ent ent[8];
	ipcbus_recv_batch batch;
	perm_cred cred;
	size_t count=0,matches=0;
	int error;
	perm_cred_current(&cred);
	cred.bus=c->id;
	error=ipcbus_conn_recv_as(c,NULL,0,ent,ARRAY_SIZE(ent),0,0,&cred,&count,&batch);
	if(error==EAGAIN)return 0;
	if(error)return SIZE_MAX;
	for(size_t i=0;i<count;i++)if(ent[i].type==type)matches++;
	ipcbus_conn_recv_finish(&batch,false);
	return matches;
}

static void test_scoped_notices(void){
	const char*path=PATH "/scoped",*service="ipcbus-selftest";
	task*t=task_current();
	mm_struct*saved=t->mm,*old=mm_new(),*next=mm_new();
	uint8_t role=t->aux_role;
	char unit[sizeof(t->aux_role_unit)];
	memcpy(unit,t->aux_role_unit,sizeof(unit));
	ipcbus_conn*conn=NULL;
	ipcbus_kpublication*pub=NULL;
	ipcbus_kchannel*ch=NULL;
	ipcbus_sub*direct=NULL,*prefix=NULL;
	int error=0;
	if(!check(old&&next,"allocate address spaces for scoped notices"))goto out;
	sched_lock_acquire();
	t->mm=old;
	t->aux_role=AUX_ROLE_SERVICE;
	strlcpy(t->aux_role_unit,service,sizeof(t->aux_role_unit));
	sched_lock_release();
	conn=ipcbus_conn_new(IPCBUS_POOL_DEFAULT,false,&error);
	pub=ipcbus_kpublication_new(service,old);
	if(!check(conn&&pub&&!ipcbus_sub_create(conn,NULL,IPCBUS_KIND_CHANNEL,path,"Changed",1,&direct)&&
		!ipcbus_sub_create_prefix(conn,NULL,IPCBUS_SUB_NAMES,IPCBUS_KIND_CHANNEL,path,2,&prefix)&&
		!ipcbus_kpublication_channel(pub,path,"Changed",conn->id,&ch),
		"stage a scoped channel with direct and prefix subscribers"))goto out;
	check(scoped_notices(conn,IPCBUS_MSG_UP)==0,"staged channel sends no UP");
	ipcbus_kpublication_open(pub);
	check(scoped_notices(conn,IPCBUS_MSG_UP)==2,"publication notifies both authorized subscribers");
	/* Model the credential and mm replacement at exec's commit point. */
	sched_lock_acquire();
	t->mm=next;
	t->aux_role=AUX_ROLE_NONE;
	t->aux_role_unit[0]=0;
	sched_lock_release();
	ipcbus_kchannel_destroy(ch);
	ch=NULL;
	check(scoped_notices(conn,IPCBUS_MSG_HANGUP)==0,"scoped HANGUP checks current address space and role");
	ipcbus_kpublication_put(pub);
	pub=ipcbus_kpublication_new(service,old);
	if(!check(pub&&!ipcbus_kpublication_channel(pub,path,"Changed",conn->id,&ch),
	   "stage a replacement for the old service"))goto out;
	ipcbus_kpublication_open(pub);
	check(scoped_notices(conn,IPCBUS_MSG_UP)==0,"scoped UP checks current address space and role");
out:
	sched_lock_acquire();
	t->mm=saved;
	t->aux_role=role;
	memcpy(t->aux_role_unit,unit,sizeof(unit));
	sched_lock_release();
	if(ch)ipcbus_kchannel_destroy(ch);
	if(direct)ipcbus_ksub_destroy(direct);
	if(prefix)ipcbus_ksub_destroy(prefix);
	if(conn)ipcbus_kconn_destroy(conn);
	ipcbus_kpublication_put(pub);
	if(old)mm_unref(old);
	if(next)mm_unref(next);
}

static int ipcbus_selftest(void){
	/* Namespaces publish their names lazily, so one prepared later in the
	 * run would look like a name this test forgot to release. */
	(void)ipcbus_namespace_prepare("/");
	static uint64_t leftover[1024];
	size_t leftover_len;
	bool leaked=false;
	passed=failed=0;
	ipcbus_writer_init(&tw,NULL,0);
	test_values();
	test_names();
	test_events();
	test_fragmented_growth();
	test_overflow();
	test_pool();
	test_kmethod();
	test_kwatch();
	test_kcall_files();
	test_kfiles_out();
	test_optional_namespace();
	test_reply_stage();
	test_scoped_notices();
	test_property();
	test_property_acl_lifetime();
	test_review_live_writes();
	test_review_nonroot_mode();
	test_review_credential_ceiling();
	test_monitor_credential_stamp();
	test_monitor_delivery_recheck();
	test_reviewed_lock_order();
	test_recv_release_progress();
	test_first_map_handover_race();
	test_orphans_many();
	test_orphan_capabilities();
	test_default_capability_properties();
	test_invalid_capabilities();
	test_property_batch_capability();
	test_live_credentials();
	test_recv_shutdown_refs();
	test_queued_credential_drop();
#ifdef CONFIG_FULL_SELFTEST
	test_queued_snapshots();
	test_recv_shutdown_race();
	test_path_bind_lock_order();
#endif
	test_order();
	test_prefix();
	test_list();
	test_bus();
	test_many();
	test_queued();
	test_kcall_wait();
	test_read_completion();
	test_caller_churn();
	test_changed_fill_bound();
	test_changed_getter_failure();
	ipcbus_writer_fini(&tw);
	selftest_wait names_wait=selftest_wait_begin("IPCBUS test names released",__FILE__,__LINE__);
	for(;;){
		int path=list_under(PATH,leftover,sizeof(leftover),&leftover_len);
		int fragment=list_under(FRAGMENT_PATH,leftover,sizeof(leftover),&leftover_len);

		leaked=path<0||fragment<0||path>0||fragment>0;
		if(path<0||fragment<0||!leaked)break;
		selftest_wait_check(&names_wait,true,"path_names=%d fragment_names=%d leaked=%u",
			path,fragment,leaked);
		task_msleep(1);
	}
	check(!leaked,"every name taken is released");
	log_info("ipcbus self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(ipcbus,"ipcbus","IPCBUS message bus self test",ipcbus_selftest,SELFTEST_DEFAULT);
