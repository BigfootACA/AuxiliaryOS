/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "camera-test"
#include<defines.h>
#include<endian.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/dma/sync-file.h>
#include<kernel/task/poll.h>
#include<kernel/task/syscall.h>
#include<kernel/task/exec.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>
#include"../../media/camera-internal.h"
#include"../../ipc/ipcbus/ipcbus-private.h"

static camera_device sensor={.path="/kernel/camera/mtcam0",.sensor=true,.graph_gen=1};
static camera_device absent={.path="/kernel/camera/mtcam-absent",.graph_gen=1};
static unsigned passed,failed;
static uint8_t answer[8192] __attribute__((aligned(8)));
static size_t answer_len;
static ipcbus_writer body,request;

static bool check(bool ok,const char*message){
	if(ok)passed++;
	else{failed++;log_error("FAIL: camera: %s",message);}
	return ok;
}

static ipcbus_view response(void){
	return ipcbus_view_get(ipcbus_view_root(answer,answer_len,NULL),"body");
}

static void begin(void){
	ipcbus_writer_init(&body,NULL,0);
	ipcbus_write_map_begin(&body);
}

static int call(ipcbus_kconn*conn,const char*path,const char*name,uint64_t gen,
	file*in,file**out,size_t capacity){
	const void*data;
	size_t len;
	ipcbus_khandle handle;
	size_t count=0;
	int status=0;
	ipcbus_write_map_end(&body);
	ipcbus_writer_init(&request,NULL,0);
	int error=camera_envelope(&request,gen,&body);
	if(!error)error=ipcbus_writer_finish(&request,&data,&len);
	if(!error)error=ipcbus_kconn_call_handles(conn,path,name,data,len,in?&in:NULL,!!in,
		answer,capacity,&answer_len,&status,0,out?&handle:NULL,out?1:0,&count);
	if(out)*out=count?handle.file:NULL;
	ipcbus_writer_fini(&request);
	ipcbus_writer_fini(&body);
	return error?:-status;
}

static void config(unsigned streams,int64_t graph){
	begin();
	camera_int(&body,"graph_gen",graph);
	camera_int(&body,"sensor",1);
	ipcbus_write_key(&body,"streams");ipcbus_write_array_begin(&body);
	for(unsigned i=0;i<streams;i++){
		ipcbus_write_map_begin(&body);
		camera_int(&body,"id",i+1);
		camera_string(&body,"source","pix");
		camera_int(&body,"format_id",1);
		camera_int(&body,"width",64);
		camera_int(&body,"height",64);
		camera_string(&body,"usage","preview");
		ipcbus_write_key(&body,"crop");ipcbus_write_map_begin(&body);
		camera_int(&body,"x",0);camera_int(&body,"y",0);
		camera_int(&body,"w",64);camera_int(&body,"h",64);
		ipcbus_write_map_end(&body);
		ipcbus_write_map_end(&body);
	}
	ipcbus_write_array_end(&body);
}

static int create(ipcbus_kconn*c,camera_device*d,unsigned streams,file**out,size_t cap){
	config(streams,d->graph_gen);
	return call(c,d->path,"CreateSession",d->graph_gen,NULL,out,cap);
}

static int oversized_body(ipcbus_kconn*c,size_t bytes){
	const void*data;
	size_t len;
	int status=0;
	uint8_t*p=zalloc(bytes);
	if(!p)return ENOMEM;
	begin();
	ipcbus_write_key(&body,"padding");
	ipcbus_write_blob(&body,p,bytes);
	ipcbus_write_map_end(&body);
	int error=ipcbus_writer_finish(&body,&data,&len);
	ipcbus_writer_init(&request,NULL,0);
	if(!error){
		ipcbus_write_map_begin(&request);
		camera_int(&request,"abi",CAMERA_ABI);
		camera_int(&request,"gen",sensor.graph_gen);
		camera_int(&request,"len",len);
		ipcbus_write_key(&request,"body");
		ipcbus_write_view(&request,ipcbus_view_root(data,len,NULL));
		ipcbus_write_map_end(&request);
		error=ipcbus_writer_finish(&request,&data,&len);
	}
	if(!error)error=ipcbus_kconn_call(c,sensor.path,"CreateSession",data,len,answer,sizeof(answer),&answer_len,&status,0);
	ipcbus_writer_fini(&request);
	ipcbus_writer_fini(&body);
	free(p);
	return error?:-status;
}

static void malformed(ipcbus_kconn*c){
	const void*data;
	size_t len;
	int status=0;
	config(1,1);
	ipcbus_write_map_end(&body);
	ipcbus_writer_init(&request,NULL,0);
	int error=camera_envelope(&request,1,&body);
	if(!error)error=ipcbus_writer_finish(&request,&data,&len);
	if(!check(!error,"build a valid camera envelope"))goto out;
	ipcbus_view root=ipcbus_view_root(data,len,NULL);
	uint8_t*abi=(void*)ipcbus_view_get(root,"abi").at;
	uint8_t*key=(void*)ipcbus_view_key_at(root,2,NULL);
	uint8_t abi_value=abi[4];
	abi[4]=2;
	error=ipcbus_kconn_call(c,sensor.path,"CreateSession",data,len,answer,sizeof(answer),&answer_len,&status,0);
	check(!error&&status==-EPROTO,"wrong ABI returns EPROTO");
	abi[4]=abi_value;
	memcpy(key,"abi",3);
	error=ipcbus_kconn_call(c,sensor.path,"CreateSession",data,len,answer,sizeof(answer),&answer_len,&status,0);
	check(error==EINVAL,"duplicate key returns EINVAL");
out:
	ipcbus_writer_fini(&request);
	ipcbus_writer_fini(&body);
	begin();
	camera_string(&body,"sensor","invalid");
	check(call(c,sensor.path,"CreateSession",1,NULL,NULL,sizeof(answer))==EINVAL,
		"wrong configuration type returns EINVAL");
	config(CAMERA_MAX_STREAMS+1,1);
	check(call(c,sensor.path,"CreateSession",1,NULL,NULL,sizeof(answer))==E2BIG,
		"too many streams returns E2BIG");
	/* A one-entry map with an eight-byte key costs 48 bytes plus its blob. */
	check(oversized_body(c,CAMERA_BODY_LIMIT-48)==EINVAL&&
		oversized_body(c,CAMERA_BODY_LIMIT-40)==E2BIG,
		"encoded body just over 60 KiB returns E2BIG");
	config(1,0);
	check(call(c,sensor.path,"CreateSession",1,NULL,NULL,sizeof(answer))==ESTALE,
		"stale graph returns ESTALE");
}

static int kill_bus(void*arg){
	ipcbus_kconn_destroy(arg);
	return 0;
}

static task*death_thread;
static ipcbus_kconn*staged_observer;
static char staged_path[256];

static size_t session_names(void){
	size_t total=0;
	ipcbus_entry_collect("/kernel/camera/mtcam0/sessions",true,NULL,0,&total);
	return total;
}

static void die_before_publish(ipcbus_kcall*call,void*data){
	strlcpy(staged_path,sensor.active->path,sizeof(staged_path));
	ipcbus_ksub*sub=NULL;
	int error=ipcbus_kconn_subscribe(staged_observer,staged_path,"Events",0,&sub);
	check(error==EACCES&&!sub,"foreign bus cannot subscribe while session is staged");
	if(sub)ipcbus_ksub_destroy(sub);
	death_thread=task_create_kernel_ex("camera-test-close",kill_bus,data,TASK_PRIORITY_DEFAULT,false);
	if(!death_thread)return;
	if(task_start(death_thread)){task_free(death_thread);death_thread=NULL;return;}
	for(unsigned i=0;i<500&&!ipcbus_kcall_cancelled(call);i++)task_msleep(1);
}

static int session_method(ipcbus_kconn*c,camera_session*s,const char*method){
	return call(c,s->path,method,s->gen,NULL,NULL,sizeof(answer));
}

static int register_buffer(ipcbus_kconn*c,camera_session*s,uint16_t stream,unsigned slot,uint64_t*cookie){
	file*buffer=NULL;
	int error=shmem_file_create("camera-test",4096,FILE_READ|FILE_WRITE,&buffer);
	if(error)return error;
	shmem_allow_sealing(buffer);
	error=shmem_add_seals(buffer,SHMEM_SEAL_SHRINK|SHMEM_SEAL_GROW|SHMEM_SEAL_SEAL);
	if(error)goto out;
	begin();
	camera_int(&body,"gen",s->gen);
	ipcbus_write_key(&body,"items");ipcbus_write_array_begin(&body);
	ipcbus_write_map_begin(&body);
	camera_int(&body,"index",slot);
	camera_int(&body,"stream",stream);
	ipcbus_write_key(&body,"fd");ipcbus_write_fd(&body,0);
	ipcbus_view format_stream=ipcbus_view_at(ipcbus_view_get(response(),"streams"),stream-1);
	ipcbus_write_key(&body,"layout");
	ipcbus_write_view(&body,ipcbus_view_get(format_stream,"layout"));
	ipcbus_write_map_end(&body);
	ipcbus_write_array_end(&body);
	error=call(c,s->path,"RegisterBuffers",s->gen,buffer,NULL,sizeof(answer));
	int64_t val;
	if(!error)error=camera_get_int(ipcbus_view_at(ipcbus_view_get(response(),"bindings"),0),"cookie",&val);
	if(!error)*cookie=val;
out:
	file_unref(buffer);
	return error;
}

static int bind_fence(ipcbus_kconn*c,camera_session*s,dma_fence**fence,uint64_t*token){
	*fence=camera_fake_fence(dma_fence_context_alloc(1),1);
	if(!*fence)return ENOMEM;
	file*fd=sync_file_create(*fence);
	if(!fd)return ENOMEM;
	begin();
	camera_int(&body,"gen",s->gen);
	ipcbus_write_key(&body,"fence");ipcbus_write_fd(&body,0);
	int error=call(c,s->path,"BindAcquire",s->gen,fd,NULL,sizeof(answer));
	file_unref(fd);
	int64_t val;
	if(!error)error=camera_get_int(response(),"token",&val);
	if(!error)*token=val;
	return error;
}

static uint64_t now_ns(void){
	timespec t={0};
	kernel_clock_gettime(CLOCK_MONOTONIC,&t);
	return (uint64_t)t.tv_sec*1000000000+t.tv_nsec;
}

static uint32_t seen(const uint32_t*p){return le32toh(__atomic_load_n(p,__ATOMIC_ACQUIRE));}
static void publish(uint32_t*p,uint32_t value){__atomic_store_n(p,htole32(value),__ATOMIC_RELEASE);}

static int submit(camera_session*s,uint64_t id,unsigned streams,const uint64_t*cookies,
	uint64_t token,uint32_t offset,uint64_t deadline){
	uint32_t tail=seen(&s->client->sq_tail);
	camera_sqe*sqe=&s->sq[tail&(CAMERA_SQ_ENTRIES-1)];
	uint32_t length=streams?16+streams*sizeof(camera_target):0;
	*sqe=(camera_sqe){
		.opcode=streams?CAMERA_CAPTURE:CAMERA_NOP,.nr_slots=htole16(streams),
		.request_id=htole64(id),.deadline_ns=htole64(deadline),
		.param_off=htole32(streams?offset:0),.param_len=htole32(length),
		.gen_lo=htole32(s->gen),.gen_hi=htole32(s->gen>>32),.max_queue_frames=htole32(64),
	};
	for(unsigned i=0;i<CAMERA_MAX_STREAMS;i++)sqe->slots[i]=htole16(i<streams?i:CAMERA_NO_SLOT);
	if(streams&&offset<=CAMERA_PARAM_BYTES-length){
		camera_tlv tlv={htole16(CAMERA_REQUEST),htole16(1),htole32(length)};
		uint64_t wire=htole64(token);
		memcpy(s->param+offset,&tlv,sizeof(tlv));
		memcpy(s->param+offset+8,&wire,8);
		for(unsigned i=0;i<streams;i++){
			camera_target t={.stream=htole16(i+1),.slot=htole16(i),.cookie=htole64(cookies[i])};
			memcpy(s->param+offset+16+i*sizeof(t),&t,sizeof(t));
		}
	}
	publish(&s->client->sq_tail,tail+1);
	return camera_ring_kick(s,1);
}

static bool expect(camera_session*s,uint64_t id,unsigned kind,int status,camera_cqe*out){
	uint32_t head=seen(&s->client->cq_head);
	for(unsigned i=0;i<1000;i++,task_msleep(1)){
		while(head!=seen(&s->header->cq_tail)){
			camera_cqe cq=s->cq[head++&(CAMERA_CQ_ENTRIES-1)];
			publish(&s->client->cq_head,head);
			if(le32toh(cq.flags)==CAMERA_EVENT)continue;
			if(out)*out=cq;
			return le32toh(cq.flags)==kind&&le64toh(cq.request_id)==id&&
				(int32_t)le32toh((uint32_t)cq.status)==status;
		}
	}
	return false;
}

static bool has_no_result(camera_session*s){
	uint32_t head=seen(&s->client->cq_head),tail=seen(&s->header->cq_tail);
	for(;head!=tail;head++)
		if(le32toh(s->cq[head&(CAMERA_CQ_ENTRIES-1)].flags)!=CAMERA_EVENT)return false;
	return true;
}

static bool snapshot(camera_session*s,const char*key,int64_t*out){
	return !ipcbus_kproperty_get(s->path,"State",answer,sizeof(answer),&answer_len,NULL)&&
		!camera_get_int(response(),key,out);
}

typedef struct scratch_sample{
	int64_t total,empty,blocked,late,sequence;
}scratch_sample;

static bool read_scratch(camera_session*s,scratch_sample*out){
	if(ipcbus_kproperty_get(s->path,"State",answer,sizeof(answer),&answer_len,NULL))return false;
	ipcbus_view state=response(),reasons=ipcbus_view_get(state,"dropped_by_reason");
	return !camera_get_int(state,"dropped_total",&out->total)&&!camera_get_int(state,"seq",&out->sequence)&&
		!camera_get_int(reasons,"NO_REQUEST",&out->empty)&&!camera_get_int(reasons,"BLOCKED",&out->blocked)&&
		!camera_get_int(reasons,"CONTROL_LATE",&out->late)&&out->total==out->empty+out->blocked+out->late;
}

static void lost_reader(ipcbus_kconn*c,camera_session*s){
	ipcbus_ksub*sub=NULL;
	if(!check(!ipcbus_kconn_subscribe(c,s->path,"Events",1,&sub),"subscribe to camera events"))return;
	mutex_lock_uninterruptible(&s->lock);
	for(unsigned i=0;i<512;i++)camera_notify(s,CAMERA_DROPPED,0,CAMERA_NO_REQUEST);
	uint64_t event=s->event_seq;
	mutex_unlock(&s->lock);
	bool lost=false;
	struct ipcbus_recv_ent e[16];
	size_t n;
	while(!ipcbus_kconn_recv(c,NULL,0,e,ARRAY_SIZE(e),0,&n)&&n){
		uint32_t release[ARRAY_SIZE(e)];
		size_t count=0;
		for(unsigned i=0;i<n;i++){
			if(e[i].type==IPCBUS_MSG_LOST)lost=true;
			if(e[i].off!=IPCBUS_OFF_NONE)release[count++]=e[i].off;
		}
		if(count)ipcbus_kconn_recv(c,release,count,NULL,0,0,&n);
	}
	int64_t seq=0;
	check(lost&&snapshot(s,"event_seq",&seq)&&(uint64_t)seq>=event,"LOST reader re-reads current State");
	ipcbus_ksub_destroy(sub);
}

static void test_ring(ipcbus_kconn**owner,ipcbus_kconn*other,file*ring){
	camera_session*s=ring->private;
	begin();camera_int(&body,"graph_gen",1);
	check(session_method(other,s,"Configure")==EACCES,"same UID foreign bus cannot configure a session");
	uint64_t cookies[2]={0};
	for(unsigned i=0;i<2;i++){
		check(!ipcbus_kproperty_get(s->path,"Format",answer,sizeof(answer),&answer_len,NULL),"read negotiated Format");
		if(!check(!register_buffer(*owner,s,i+1,i,&cookies[i]),"register sealed synthetic output"))return;
	}
	begin();camera_int(&body,"graph_gen",1);
	if(!check(!session_method(*owner,s,"Configure"),"configure owner's session"))return;
	mutex_lock_uninterruptible(&s->lock);
	uint32_t wrap=UINT32_MAX-1;
	s->sq_head=s->sq_seen=s->cq_head=s->cq_tail=wrap;
	publish(&s->header->sq_head,wrap);publish(&s->client->sq_tail,wrap);
	publish(&s->header->cq_tail,wrap);publish(&s->client->cq_head,wrap);
	mutex_unlock(&s->lock);
	begin();
	if(!check(!session_method(*owner,s,"Start"),"start synthetic camera"))return;
	camera_cqe a={0},b={0};
	check(!submit(s,1,1,cookies,0,8,0)&&expect(s,1,CAMERA_FRAME,0,&a)&&
		expect(s,1,CAMERA_DONE,0,&b)&&a.sof_or_event==b.sof_or_event&&a.sof_or_event&&
		seen(&s->client->cq_head)<16,"partial request publishes one FRAME and DONE across CQ wrap");
	check(!submit(s,2,2,cookies,0,8,0)&&expect(s,2,CAMERA_FRAME,0,&a)&&
		expect(s,2,CAMERA_FRAME,0,&b)&&a.stream!=b.stream&&a.sof_or_event==b.sof_or_event&&
		expect(s,2,CAMERA_DONE,0,NULL)&&seen(&s->header->sq_head)==0&&has_no_result(s),
		"multi-stream request shares SOF, has unique completions and wraps SQ");
	uint64_t stale[2]={cookies[0]+1,cookies[1]};
	check(!submit(s,3,1,stale,0,8,0)&&expect(s,3,CAMERA_REJECT,-ESTALE,NULL),
		"stale slot cookie rejects the SQE");
	check(!submit(s,4,1,cookies,0,UINT32_MAX-7,0)&&expect(s,4,CAMERA_REJECT,-EINVAL,NULL),
		"offset overflow rejects the SQE");
	dma_fence*fence=NULL;
	uint64_t token;
	if(!check(!bind_fence(*owner,s,&fence,&token),"bind pending acquire fence"))goto out;
	check(!submit(s,5,1,cookies,token,8,0),"accept a request waiting for its fence");
	/* The client owns these bytes again once it sees sq_head. */
	memset(s->param+8,0xff,32);
	memset(&s->sq[(seen(&s->header->sq_head)-1)&(CAMERA_SQ_ENTRIES-1)],0xff,sizeof(camera_sqe));
	scratch_sample first={0},second={0};
	bool sampled=read_scratch(s,&first);
	task_msleep(45);
	check(sampled&&read_scratch(s,&second)&&has_no_result(s)&&second.blocked>first.blocked&&
		second.empty==first.empty&&second.late==first.late&&
		second.blocked-first.blocked==second.sequence-first.sequence,
		"unsignaled fence counts one BLOCKED scratch frame per SOF");
	dma_fence_signal(fence);
	check(expect(s,5,CAMERA_FRAME,0,NULL)&&expect(s,5,CAMERA_DONE,0,NULL),
		"request completes using its copied SQE and parameters");
	dma_fence_put(fence);fence=NULL;
	if(!check(!bind_fence(*owner,s,&fence,&token),"bind faulting acquire fence"))goto out;
	check(!submit(s,6,1,cookies,token,8,0),"accept a request before fence fault");
	dma_fence_set_error(fence,-EFAULT);dma_fence_signal(fence);
	check(expect(s,6,CAMERA_FRAME,-EFAULT,NULL)&&expect(s,6,CAMERA_DONE,-EFAULT,NULL),
		"negative acquire status propagates to FRAME and DONE once");
	dma_fence_put(fence);fence=NULL;
	if(!check(!bind_fence(*owner,s,&fence,&token),"bind fence for timeout"))goto out;
	check(!submit(s,7,1,cookies,token,8,now_ns()+40000000)&&
		expect(s,7,CAMERA_FRAME,-ETIMEDOUT,NULL)&&expect(s,7,CAMERA_DONE,-ETIMEDOUT,NULL),
		"accepted unsignaled request times out without payload");
	dma_fence_signal(fence);
	check(has_no_result(s),"late signal cannot produce duplicate completions");
	dma_fence_put(fence);fence=NULL;
	lost_reader(*owner,s);
	/* Retire event records already copied by the reader before filling CQ. */
	publish(&s->client->cq_head,seen(&s->header->cq_tail));
	if(!check(!bind_fence(*owner,s,&fence,&token)&&!submit(s,8,1,cookies,token,8,0),
	   "accept a request before revocation"))goto out;
	begin();camera_int(&body,"reason",CAMERA_GRANT_REVOKED);
	check(!session_method(*owner,s,"Close"),"revoke camera owner");
	dma_fence_signal(fence);
	check(expect(s,8,CAMERA_FRAME,-EACCES,NULL)&&expect(s,8,CAMERA_DONE,-EACCES,NULL)&&
		has_no_result(s)&&!sensor.active,"revocation wins against a late fence signal");
out:
	dma_fence_put(fence);
}

static file*running_session(ipcbus_kconn*c,uint64_t*cookie){
	file*ring=NULL;
	if(!check(!create(c,&sensor,1,&ring,sizeof(answer))&&ring,"create a fresh camera session"))return NULL;
	camera_session*s=ring->private;
	begin();camera_int(&body,"graph_gen",1);
	if(!check(!session_method(c,s,"Configure")&&!register_buffer(c,s,1,0,cookie),"configure one stream")){
		file_unref(ring);
		return NULL;
	}
	begin();
	if(!check(!session_method(c,s,"Start"),"start single stream session")){
		file_unref(ring);
		return NULL;
	}
	return ring;
}

static void test_pressure(ipcbus_kconn*c){
	uint64_t cookie;
	file*ring=running_session(c,&cookie);
	if(!ring)return;
	camera_session*s=ring->private;
	bool ok=true;
	for(unsigned i=1;i<=CAMERA_CQ_ENTRIES-CAMERA_EVENT_RESERVE;i++){
		if(submit(s,i,0,NULL,0,0,0)){ok=false;break;}
		for(unsigned wait=0;wait<100;wait++){
			mutex_lock_uninterruptible(&s->lock);
			bool done=s->job_cq==i;
			mutex_unlock(&s->lock);
			if(done)break;
			task_msleep(1);
		}
	}
	mutex_lock_uninterruptible(&s->lock);
	for(unsigned i=0;i<CAMERA_EVENT_RESERVE;i++)camera_notify(s,CAMERA_DROPPED,0,CAMERA_NO_REQUEST);
	ok=ok&&s->cq_tail-s->cq_head==CAMERA_CQ_ENTRIES;
	mutex_unlock(&s->lock);
	uint32_t head=seen(&s->header->sq_head);
	check(ok&&submit(s,25,0,NULL,0,0,0)==EBUSY&&seen(&s->header->sq_head)==head,
		"full CQ blocks admission without advancing the SQ head");
	/* Keep the next independent SOF from waking the poll source. */
	mutex_lock_uninterruptible(&s->lock);
	s->next_sof=now_ns()+1000000000;
	s->pending_event=0;
	mutex_unlock(&s->lock);
	wait_queue*queues[1];
	uint64_t generations[1];
	poll_table table={.queues=queues,.generations=generations,.capacity=1};
	ok=!(file_poll(ring,&table)&POLLOUT)&&table.count==1;
	publish(&s->client->cq_head,seen(&s->header->cq_tail));
	int error=camera_ring_kick(s,0);
	check(ok&&!error&&poll_table_sources_changed(&table)&&(file_poll(ring,NULL)&POLLOUT),
		"CQ acknowledgement wakes a registered POLLOUT waiter");
	poll_table_release(&table);
	/* A mixed half-word update cannot jump ahead of the published CQ. */
	publish(&s->client->cq_head,UINT32_C(0x00010000));
	error=camera_ring_kick(s,1);
	check((error==EPROTO||error==EPIPE)&&seen(&s->header->flags)==(CAMERA_FAILED|CAMERA_HUP),
		"torn CQ counter closes the ring without reclaiming unread data");
	file_unref(ring);
}

static void test_sq_counter(ipcbus_kconn*c){
	uint64_t cookie;
	file*ring=running_session(c,&cookie);
	if(!ring)return;
	camera_session*s=ring->private;
	uint32_t head=seen(&s->header->sq_head);
	publish(&s->client->sq_tail,UINT32_C(0x00010000));
	int error=camera_ring_kick(s,1);
	check((error==EPROTO||error==EPIPE)&&seen(&s->header->sq_head)==head&&
		seen(&s->header->flags)==(CAMERA_FAILED|CAMERA_HUP),
		"torn SQ counter closes the ring without consuming an SQE");
	file_unref(ring);
}

static void test_ring_mapping(ipcbus_kconn*c){
	file*ring=NULL;
	if(!check(!create(c,&sensor,1,&ring,sizeof(answer))&&ring,"create ring for mapping checks"))return;
	camera_session*s=ring->private;
	mm_struct*mm=mm_new(),*replacement=mm_new(),*child=NULL;
	const uintn_t addr=0x2000000;
	if(!check(mm&&replacement,"allocate two address spaces"))goto out;
	s->owner_mm=mm_ref(mm);
	unsigned refs=__atomic_load_n(&s->backing->refcnt,__ATOMIC_ACQUIRE);
	if(!check(!ring->ops->map_user(ring,mm,addr,0,PAGE_SIZE,VM_READ,VM_SHARED),
	    "map the owner ring header"))goto out;
	check(ring->ops->map_user(ring,replacement,addr,0,PAGE_SIZE,VM_READ,VM_SHARED)==EACCES,
		"a replacement address space cannot map the old ring");
	check(mm_protect_area(mm,addr,PAGE_SIZE,VM_READ|VM_WRITE)==EACCES&&
		mm_protect_area(mm,addr,PAGE_SIZE,VM_READ|VM_EXEC)==EACCES,
		"mprotect cannot add permissions to the ring header");
	task*t=task_current();
	mm_struct*saved=t->mm;
	t->mm=mm;
	intn_t advice=syscall_dispatch(SYS_madvise,addr,PAGE_SIZE,11,0,0,0);
	t->mm=saved;
	child=mm_clone(mm);
	check(!advice&&child&&!mm_find_area(child,addr)&&
		__atomic_load_n(&s->backing->refcnt,__ATOMIC_ACQUIRE)==refs+1,
		"MADV_DOFORK and fork leave the private ring and its backing with the owner");
	uintn_t moved=mm_remap_area(mm,addr,PAGE_SIZE,2*PAGE_SIZE,true);
	check(!moved&&mm_find_area(mm,addr)&&mm_find_area(mm,addr)->end==addr+PAGE_SIZE,
		"mremap cannot grow the authorized ring region");
	check(!mm_unmap_area(mm,moved?:addr,moved?2*PAGE_SIZE:PAGE_SIZE)&&
		__atomic_load_n(&s->backing->refcnt,__ATOMIC_ACQUIRE)==refs,
		"unmapping a ring region returns its backing reference");
	char*argv[]={"/usr/bin/esysmgr","--test",NULL};
	char*envp[]={"PATH=/bin",NULL};
	exec_request request={.path="/usr/bin/esysmgr",.argv=argv,.envp=envp};
	exec_image image={0};
	int error=exec_image_prepare_request(&request,&image);
	check(!error&&image.mm&&!mm_find_area(image.mm,addr),
		"exec installs a new mm without the kernel-owned ring mapping");
	exec_image_discard(&image);
out:
	if(child)mm_unref(child);
	if(replacement)mm_unref(replacement);
	if(mm)mm_unref(mm);
	file_unref(ring);
}

static void test_owner_death(ipcbus_kconn**owner,ipcbus_kconn*next){
	uint64_t cookie,token;
	file*ring=running_session(*owner,&cookie);
	if(!ring)return;
	camera_session*s=ring->private;
	dma_fence*fence=NULL;
	if(check(!bind_fence(*owner,s,&fence,&token)&&!submit(s,1,1,&cookie,token,8,0),
	   "accept fenced request before owner dies")){
		uint32_t ack=seen(&s->client->cq_head);
		ipcbus_kconn_destroy(*owner);
		*owner=NULL;
		file*replacement=NULL;
		check(seen(&s->client->cq_head)==ack&&seen(&s->header->flags)==CAMERA_HUP&&
			!create(next,&sensor,1,&replacement,sizeof(answer))&&replacement,
			"owner death releases the route before any CQ acknowledgement");
		if(replacement)file_unref(replacement);
		dma_fence_signal(fence);
		check(expect(s,1,CAMERA_FRAME,-ECANCELED,NULL)&&expect(s,1,CAMERA_DONE,-ECANCELED,NULL)&&
			has_no_result(s),"owner death completes accepted jobs once");
	}
	dma_fence_put(fence);
	file_unref(ring);
}

static int camera_selftest(void){
	ipcbus_kconn*a=NULL,*b=NULL,*dying=NULL;
	file*ring=NULL,*other=NULL;
	int error=camera_device_publish(&sensor);
	if(!error)error=camera_device_publish(&absent);
	if(!error)error=ipcbus_kconn_create(IPCBUS_POOL_DEFAULT,&a);
	if(!error)error=ipcbus_kconn_create(IPCBUS_POOL_DEFAULT,&b);
	if(!check(!error,"publish isolated camera fixtures and create two buses"))goto out;
	check(!ipcbus_kproperty_get("/kernel/camera","Version",answer,sizeof(answer),&answer_len,NULL),
		"read camera ABI bootstrap version");
	check(!ipcbus_kproperty_get(sensor.path,"Graph",answer,sizeof(answer),&answer_len,NULL)&&
		ipcbus_view_count(ipcbus_view_get(response(),"entities"))==2,"read sensor graph");
	malformed(a);
	check(create(a,&absent,1,&other,sizeof(answer))==ENODEV&&!other,"sensorless fixture returns ENODEV");
	size_t names=session_names();
	check(create(a,&sensor,1,&other,8)==EMSGSIZE&&!other&&!sensor.active&&session_names()==names,
		"reply staging rolls back route, names and ring");
	if(!ipcbus_kconn_create(IPCBUS_POOL_DEFAULT,&dying)){
		ipcbus_stats before,after;
		ipcbus_stats_get(&before);
		staged_observer=b;
		sensor.before_publish=die_before_publish;
		sensor.test_data=dying;
		error=create(dying,&sensor,2,&other,sizeof(answer));
		sensor.before_publish=NULL;
		if(death_thread){
			int code;
			task_join(death_thread,&code);
			death_thread=NULL;
			dying=NULL;
		}
		ipcbus_stats_get(&after);
		size_t names_after=session_names();
		/* The active IPCBus call drops its staged publication references on return. */
		if(error==ECONNRESET)selftest_wait_while_state(
			sensor.active||names_after!=names||before.properties!=after.properties||
			before.values!=after.values||before.subs!=after.subs||before.conns!=after.conns+1,
			"active=%p names=%zu/%zu properties=%u/%u values=%u/%u subs=%u/%u connections=%u/%u",
			(void*)sensor.active,names_after,names,before.properties,after.properties,
			before.values,after.values,before.subs,after.subs,before.conns,after.conns
		){
			task_msleep(1);
			ipcbus_stats_get(&after);
			names_after=session_names();
		}
		sensor.test_data=NULL;
		bool clean=error==ECONNRESET&&!other&&!sensor.active&&staged_path[0]&&
			names_after==names&&before.properties==after.properties&&
			before.values==after.values&&before.subs==after.subs&&
			before.conns==after.conns+1;
		if(!clean)log_error("camera bus-death cleanup: error=%d other=%d active=%p staged=%d names=%zu/%zu properties=%u/%u values=%u/%u subs=%u/%u connections=%u/%u",
			error,other!=NULL,(void*)sensor.active,staged_path[0]!=0,names_after,names,
			before.properties,after.properties,before.values,after.values,
			before.subs,after.subs,before.conns,after.conns);
		check(clean,
			"bus death before publication releases session names and IPCBus references");
		if(other){file_unref(other);other=NULL;}
	}
	if(!check(!create(a,&sensor,2,&ring,sizeof(answer))&&ring,"create a session and receive its ring FD"))goto out;
	check(create(b,&sensor,2,&other,sizeof(answer))==EBUSY&&!other,"second bus with same UID cannot reserve the route");
	test_ring(&a,b,ring);
	file_unref(ring);ring=NULL;
	test_pressure(a);
	test_sq_counter(a);
	test_ring_mapping(a);
	test_owner_death(&a,b);
out:
	if(other)file_unref(other);
	if(ring)file_unref(ring);
	if(dying)ipcbus_kconn_destroy(dying);
	if(b)ipcbus_kconn_destroy(b);
	if(a)ipcbus_kconn_destroy(a);
	log_info("camera self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(mtcam,"mtcam","camera v1 graph, ownership and request ring",camera_selftest,SELFTEST_DEFAULT);
