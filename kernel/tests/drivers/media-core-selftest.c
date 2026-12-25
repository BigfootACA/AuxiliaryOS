/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "media-test"
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/mman.h>
#include<linux/sync_file.h>
#include<kernel/core/log.h>
#include<kernel/dma/fence.h>
#include<kernel/dma/sync-file.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/mm/shmem.h>
#include<kernel/mm/vma.h>
#include<kernel/task/fd.h>
#include<kernel/task/poll.h>
#include<kernel/task/task-api.h>
#include<kernel/task/sync.h>
#include<kernel/task/syscall.h>
#include<kernel/tests/selftest.h>
#include"../../media/core-internal.h"
#include"../../ipc/ipcbus/ipcbus-private.h"

extern void media_test_set_limits(unsigned sessions,uint64_t buffers,
	uint64_t params);
extern void media_test_fail_objects(bool fail);
extern void media_test_fail_ring(bool fail);

static unsigned passed,failed;
static media_device*test_dev;
static media_job*held_job;
static bool held_ready;
static mutex held_lock=mutex_initiator("media-test-job");
static mutex submit_lock=mutex_initiator("media-test-submit");

typedef struct test_dma_fence{
	dma_fence base;
	spinlock lock;
}test_dma_fence;

static const char*test_fence_name(dma_fence*f){(void)f;return "media-test";}
static void test_fence_release(dma_fence*f){
	free(container_of(f,test_dma_fence,base));
}
static const dma_fence_ops test_fence_ops={
	.get_driver_name=test_fence_name,
	.get_timeline_name=test_fence_name,
	.release=test_fence_release,
};

static dma_fence*new_test_fence(bool signaled){
	test_dma_fence*f=zalloc(sizeof(*f));
	if(!f)return NULL;
	spinlock_init(&f->lock);
	dma_fence_init(&f->base,&test_fence_ops,&f->lock,
		dma_fence_context_alloc(1),1);
	f->base.signaled=signaled;
	return &f->base;
}

static bool check(bool good,const char*message){
	if(good)passed++;
	else{failed++;log_error("FAIL: media-core: %s",message);}
	return good;
}

static int test_configure(media_session*session,ipcbus_view config,
	media_format*out){
	(void)session;
	if(!config.at||ipcbus_view_type(config)!=IPCBUS_TYPE_MAP)return EINVAL;
	int64_t width=64,height=64;
	ipcbus_view w=ipcbus_view_get(config,"width");
	ipcbus_view h=ipcbus_view_get(config,"height");
	if(w.at&&!ipcbus_view_int(w,&width))return EINVAL;
	if(h.at&&!ipcbus_view_int(h,&height))return EINVAL;
	if(width<16||width>4096||height<16||height>4096)return EINVAL;
	*out=(media_format){.width=(uint32_t)width,.height=(uint32_t)height,
		.coded_min_buffers=1,.raw_min_buffers=1,
		.coded_format="test",.raw_fourcc="FWHT"};
	return 0;
}

static int test_submit(media_session*session,media_job*job){
	(void)session;
	mutex_lock_uninterruptible(&held_lock);
	if(held_job){
		mutex_unlock(&held_lock);
		return EBUSY;
	}
	held_job=job;
	held_ready=false;
	mutex_unlock(&held_lock);
	void*addr=NULL;
	if(job->sqe.nr_slots&&job->sqe.slots[0]!=AUX_MEDIA_SLOT_NONE){
		int r=media_job_slot_map(job,job->sqe.slots[0],true,&addr);
		if(r){
			mutex_lock_uninterruptible(&held_lock);
			if(held_job==job)held_job=NULL;
			mutex_unlock(&held_lock);
			return r;
		}
		((uint8_t*)addr)[0]=0x5a;
	}
	__atomic_store_n(&held_ready,true,__ATOMIC_RELEASE);
	return 0;
}

static void test_flush(media_session*session){
	(void)session;
}

static bool close_held;
static completion close_entered,close_release;

static void test_close(media_session*session){
	(void)session;
	if(__atomic_load_n(&close_held,__ATOMIC_ACQUIRE)){
		complete(&close_entered);
		wait_for_completion(&close_release);
	}
	mutex_lock_uninterruptible(&held_lock);
	media_job*job=held_job;
	held_job=NULL;
	mutex_unlock(&held_lock);
	if(job)media_job_complete(job,-ECANCELED,0,job->sqe.pts,
		AUX_MEDIA_SLOT_NONE,0,0);
}

static const media_device_ops test_ops={
	.configure=test_configure,.submit=test_submit,
	.flush=test_flush,.close=test_close,
};

static const char*const test_profiles[]={"baseline",NULL};
static const char*const test_coded_formats[]={"test",NULL};
static const char*const test_modifiers[]={"linear",NULL};
static const media_caps_raw test_raw[]={{.fourcc="FWHT",
	.modifiers=test_modifiers}};
static const char*const test_features[]={"test",NULL};
static const media_caps test_caps[]={{
	.codec="test",.direction="decode",.model="stateful",
	.profiles=test_profiles,.coded_formats=test_coded_formats,
	.max_bitstream_size=1024*1024,.raw=test_raw,.nraw=1,
	.width={16,4096,1},.height={16,4096,1},.max_mbps=1000000,
	.max_sessions=4,.frame_slots={1,16},.bitstream_slots=16,
	.align={16,16,4096},.features=test_features,
	.stateless_decode_modes=NULL,.stateless_start_codes=NULL,
	.stateless_params=NULL,
}};

static const media_device_info test_info={
	.driver="media-test",.bus_info="virtual",.model="media core self test",
	.firmware="none",.version=1,.flags=0,
};

static const media_device_desc test_desc={
	.name="mediatest0",.info=&test_info,.caps=test_caps,
	.ncaps=ARRAY_SIZE(test_caps),.ops=&test_ops,.priv=NULL,
	.max_sessions=4,
};

static int property_get(const char*path,const char*name,uint8_t*buffer,
	size_t cap,ipcbus_view*out){
	size_t length=0;
	int r=ipcbus_kproperty_get(path,name,buffer,cap,&length,NULL);
	if(r)return r;
	*out=ipcbus_view_root(buffer,length,NULL);
	return 0;
}

static bool array_contains_string(ipcbus_view array,const char*value){
	if(!array.at||ipcbus_view_type(array)!=IPCBUS_TYPE_ARRAY)return false;
	size_t count=ipcbus_view_count(array);
	for(size_t i=0;i<count;i++){
		ipcbus_view entry=ipcbus_view_at(array,(uint32_t)i);
		const char*text=ipcbus_view_string(entry,NULL);
		if(text&&!strcmp(text,value))return true;
	}
	return false;
}

typedef struct worker_ctx{
	media_session*session;
	file*ring;
	mm_struct*mm;
	uintn_t count_address;
	uint64_t user_data_base;
}worker_ctx;

static int ring_nop_batch(media_session*session,file*ring,
	mm_struct*mm,uintn_t count_address,unsigned count,uint64_t user_data);

static int worker_submit(void*opaque){
	worker_ctx*ctx=opaque;
	mutex_lock_uninterruptible(&submit_lock);
	int r=ring_nop_batch(ctx->session,ctx->ring,ctx->mm,
		ctx->count_address,16,ctx->user_data_base);
	mutex_unlock(&submit_lock);
	return r;
}

static int ring_nop_batch(media_session*session,file*ring,
	mm_struct*mm,uintn_t count_address,unsigned count,uint64_t user_data){
	if(count>session->hdr->sq_entries)return EINVAL;
	uint32_t tail=__atomic_load_n(&session->hdr->sq_tail,__ATOMIC_ACQUIRE);
	for(unsigned i=0;i<count;i++)
		*(aux_media_sqe*)((uint8_t*)session->sq+(uint64_t)((tail+i)&
			(session->hdr->sq_entries-1))*AUX_MEDIA_SQE_SIZE)=
			(aux_media_sqe){.opcode=AUX_MEDIA_OP_NOP,
			.user_data=user_data+i,.generation=1};
	__atomic_store_n(&session->hdr->sq_tail,tail+count,__ATOMIC_RELEASE);
	uint32_t doorbell=count;
	if(mm_copy_to_user(mm,count_address,&doorbell,sizeof(doorbell)))
		return EFAULT;
	size_t writes=0;
	return file_write_user(ring,mm,count_address,sizeof(doorbell),&writes);
}

static bool reap_nop_set(media_session*session,unsigned count,
	uint64_t first){
	uint32_t head=__atomic_load_n(&session->hdr->cq_head,
		__ATOMIC_ACQUIRE);
	uint32_t tail=__atomic_load_n(&session->hdr->cq_tail,
		__ATOMIC_ACQUIRE);
	if((uint32_t)(tail-head)!=count)return false;
	for(unsigned i=0;i<count;i++){
		aux_media_cqe*entry=(aux_media_cqe*)((uint8_t*)session->cq+
			(uint64_t)((head+i)&(session->hdr->cq_entries-1))*
			AUX_MEDIA_CQE_SIZE);
		if(entry->result||entry->user_data-first>=count)return false;
	}
	for(unsigned i=0;i<count;i++)for(unsigned j=i+1;j<count;j++){
		aux_media_cqe*a=(aux_media_cqe*)((uint8_t*)session->cq+
			(uint64_t)((head+i)&(session->hdr->cq_entries-1))*
			AUX_MEDIA_CQE_SIZE);
		aux_media_cqe*b=(aux_media_cqe*)((uint8_t*)session->cq+
			(uint64_t)((head+j)&(session->hdr->cq_entries-1))*
			AUX_MEDIA_CQE_SIZE);
		if(a->user_data==b->user_data)return false;
	}
	__atomic_store_n(&session->hdr->cq_head,head+count,
		__ATOMIC_RELEASE);
	return true;
}

static int submit_sqe(media_session*session,file*ring,mm_struct*mm,
	uintn_t count_address,const aux_media_sqe*sqe){
	uint32_t tail=__atomic_load_n(&session->hdr->sq_tail,
		__ATOMIC_ACQUIRE);
	memcpy((aux_media_sqe*)((uint8_t*)session->sq+(uint64_t)(tail&
		(session->hdr->sq_entries-1))*AUX_MEDIA_SQE_SIZE),sqe,
		sizeof(*sqe));
	__atomic_store_n(&session->hdr->sq_tail,tail+1,__ATOMIC_RELEASE);
	uint32_t doorbell=1;
	if(mm_copy_to_user(mm,count_address,&doorbell,sizeof(doorbell)))
		return EFAULT;
	size_t writes=0;
	return file_write_user(ring,mm,count_address,sizeof(doorbell),
		&writes);
}

static int register_slot_file(media_session*session,file*slot,uint16_t index,
	uint64_t size,int32_t*status){
	static uint8_t reply_buffer[256];
	static ipcbus_writer writer;
	const void*request;
	size_t request_len=0,reply_len=0;
	ipcbus_khandle handles[1];
	size_t handle_count=0;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"slots");
	ipcbus_write_array_begin(&writer);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"index");ipcbus_write_int(&writer,index);
	ipcbus_write_key(&writer,"role");ipcbus_write_string(&writer,"frame");
	ipcbus_write_key(&writer,"fd");ipcbus_write_fd(&writer,0);
	ipcbus_write_key(&writer,"size");ipcbus_write_int(&writer,(int64_t)size);
	ipcbus_write_map_end(&writer);
	ipcbus_write_array_end(&writer);
	ipcbus_write_map_end(&writer);
	int r=ipcbus_writer_finish(&writer,&request,&request_len);
	if(!r)r=ipcbus_kconn_call_handles(NULL,session->path,"RegisterBuffers",
		request,request_len,&slot,1,reply_buffer,sizeof(reply_buffer),
		&reply_len,status,0,handles,1,&handle_count);
	ipcbus_writer_fini(&writer);
	if(handle_count)file_unref(handles[0].file);
	return handle_count?EIO:r;
}

static int submit_default_geometry(media_session*session,file*ring,
	mm_struct*mm,uintn_t count_address,const aux_media_sqe*sqe){
	uint32_t tail=__atomic_load_n(&session->hdr->sq_tail,
		__ATOMIC_ACQUIRE);
	memcpy(session->sq+(uint64_t)(tail&(AUX_MEDIA_SQ_ENTRIES_DEFAULT-1))*
		AUX_MEDIA_SQE_SIZE,sqe,sizeof(*sqe));
	__atomic_store_n(&session->hdr->sq_tail,tail+1,__ATOMIC_RELEASE);
	uint32_t count=1;
	if(mm_copy_to_user(mm,count_address,&count,sizeof(count)))return EFAULT;
	size_t writes=0;
	return file_write_user(ring,mm,count_address,sizeof(count),&writes);
}

static aux_media_cqe*default_cqe(media_session*session,uint32_t index){
	return (aux_media_cqe*)((uint8_t*)session->cq+
		(uint64_t)(index&(AUX_MEDIA_CQ_ENTRIES_DEFAULT-1))*
		AUX_MEDIA_CQE_SIZE);
}

static void wait_cq_tail(media_session*session,uint32_t unexpected){
	for(unsigned i=0;i<2000;i++){
		if(__atomic_load_n(&session->hdr->cq_tail,__ATOMIC_ACQUIRE)!=
		   unexpected)break;
		task_msleep(1);
	}
}

static bool check_ring_geometry_trust(media_session*session,file*ring,
	mm_struct*mm,uintn_t count_address){
	uint32_t sq_head=__atomic_load_n(&session->hdr->sq_head,
		__ATOMIC_ACQUIRE);
	uint32_t cq_head=__atomic_load_n(&session->hdr->cq_head,
		__ATOMIC_ACQUIRE);
	aux_media_sqe param={.opcode=AUX_MEDIA_OP_DECODE,.generation=1,
		.param_offset=0xffe00000U,.param_size=AUX_MEDIA_PARAM_MAX,
		.user_data=0x4800000};
	int r=submit_default_geometry(session,ring,mm,count_address,&param);
	session->hdr->sq_entries=0;
	session->hdr->cq_entries=0x10000U;
	session->hdr->param_size=UINT32_MAX;
	session->hdr->sq_head=sq_head;
	session->hdr->cq_head=cq_head;
	session->hdr->cq_tail=cq_head;
	uint32_t count=1;
	if(!r&&mm_copy_to_user(mm,count_address,&count,sizeof(count)))r=EFAULT;
	size_t writes=0;
	if(!r)r=file_write_user(ring,mm,count_address,sizeof(count),&writes);
	wait_cq_tail(session,cq_head);
	aux_media_cqe cqe=*default_cqe(session,cq_head);
	bool good=!r&&cqe.result==-EINVAL&&cqe.user_data==0x4800000;
	session->hdr->sq_entries=AUX_MEDIA_SQ_ENTRIES_DEFAULT;
	session->hdr->cq_entries=AUX_MEDIA_CQ_ENTRIES_DEFAULT;
	session->hdr->param_size=AUX_MEDIA_PARAM_SIZE_DEFAULT;
	session->hdr->cq_head=cq_head+1;
	aux_media_sqe nop={.opcode=AUX_MEDIA_OP_NOP,.generation=1,
		.user_data=0x4800001};
	r=submit_default_geometry(session,ring,mm,count_address,&nop);
	session->hdr->cq_tail=0x8000U;
	session->hdr->cq_entries=0x10000U;
	if(!r&&mm_copy_to_user(mm,count_address,&count,sizeof(count)))r=EFAULT;
	if(!r)r=file_write_user(ring,mm,count_address,sizeof(count),&writes);
	wait_cq_tail(session,0x8000U);
	cqe=*default_cqe(session,cq_head+1);
	good=good&&!r&&!cqe.result&&cqe.user_data==0x4800001;
	session->hdr->cq_entries=AUX_MEDIA_CQ_ENTRIES_DEFAULT;
	session->hdr->cq_head=cq_head+2;
	return check(good,
		"shared ring geometry cannot redirect SQ or CQ accesses");
}

static int retry_pending(media_session*session,file*ring,mm_struct*mm,
	uintn_t count_address){
	(void)session;
	uint32_t count=1;
	if(mm_copy_to_user(mm,count_address,&count,sizeof(count)))return EFAULT;
	size_t writes=0;
	return file_write_user(ring,mm,count_address,sizeof(count),&writes);
}

static bool reap_cqe(media_session*session,int result,uint32_t flags,
	uint64_t user_data){
	uint32_t head=__atomic_load_n(&session->hdr->cq_head,
		__ATOMIC_ACQUIRE);
	uint32_t tail=__atomic_load_n(&session->hdr->cq_tail,
		__ATOMIC_ACQUIRE);
	if((uint32_t)(tail-head)!=1)return false;
	aux_media_cqe*cqe=(aux_media_cqe*)((uint8_t*)session->cq+
		(uint64_t)(head&(session->hdr->cq_entries-1))*
		AUX_MEDIA_CQE_SIZE);
	bool good=cqe->result==result&&cqe->flags==flags&&
		cqe->user_data==user_data;
	__atomic_store_n(&session->hdr->cq_head,head+1,
		__ATOMIC_RELEASE);
	return good;
}

static void build_generation_request(ipcbus_writer*w,
	const void**data,size_t*len){
	ipcbus_writer_init(w,NULL,0);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"generation");ipcbus_write_int(w,1);
	ipcbus_write_map_end(w);
	(void)!ipcbus_writer_finish(w,data,len);
}

static bool check_session_owner(ipcbus_kconn*intruder,
	media_session*session){
	static uint8_t answer[256];
	static ipcbus_writer writer;
	const void*data;
	size_t len=0;
	int32_t status=0;
	build_generation_request(&writer,&data,&len);
	int r=ipcbus_kconn_call(intruder,session->path,"Configure",data,len,
		answer,sizeof(answer),&len,&status,0);
	ipcbus_writer_fini(&writer);
	bool denied=r||status;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_map_end(&writer);
	len=0;status=0;
	r=ipcbus_writer_finish(&writer,&data,&len);
	if(!r)r=ipcbus_kconn_call(intruder,session->path,"Flush",data,len,
		answer,sizeof(answer),&len,&status,0);
	ipcbus_writer_fini(&writer);
	return check(denied&&(r||status),
		"another bus cannot control a kernel-owned media session");
}

static bool check_media_method_restriction(media_session*session){
	ipcbus_perm copy;
	perm_cred unpriv={.uid=2001,.gid=2001};
	bool allowed;
	if(!session||!session->configure_m)return false;
	ipcbus_perm_copy(session->configure_m->entry,&session->configure_m->perm,&copy);
	allowed=ipcbus_perm_allows(session->configure_m->entry,&copy,&unpriv,PERM_EXEC);
	ipcbus_perm_fini(&copy);
	return check(!allowed,"an unprivileged caller cannot invoke media session methods");
}

static bool reap_nop(media_session*session,unsigned count,
	uint64_t user_data_base){
	uint32_t head=__atomic_load_n(&session->hdr->cq_head,__ATOMIC_ACQUIRE);
	uint32_t tail=__atomic_load_n(&session->hdr->cq_tail,__ATOMIC_ACQUIRE);
	if((uint32_t)(tail-head)!=count)return false;
	aux_media_cqe*cqe=(aux_media_cqe*)session->cq;
	for(unsigned i=0;i<count;i++){
		aux_media_cqe*entry=&cqe[(head+i)&(session->hdr->cq_entries-1)];
		if(entry->result||entry->user_data!=user_data_base+i)return false;
	}
	__atomic_store_n(&session->hdr->cq_head,head+count,__ATOMIC_RELEASE);
	return true;
}

static bool pop_cqe(media_session*session,aux_media_cqe*out){
	uint32_t head=__atomic_load_n(&session->hdr->cq_head,__ATOMIC_ACQUIRE);
	uint32_t tail=__atomic_load_n(&session->hdr->cq_tail,__ATOMIC_ACQUIRE);
	if(head==tail)return false;
	*out=*(aux_media_cqe*)((uint8_t*)session->cq+(uint64_t)(head&
		(session->hdr->cq_entries-1))*AUX_MEDIA_CQE_SIZE);
	__atomic_store_n(&session->hdr->cq_head,head+1,__ATOMIC_RELEASE);
	return true;
}

static int test_sync_fd(bool signaled){
	dma_fence*f=new_test_fence(signaled);
	if(!f)return -ENOMEM;
	file*fo=sync_file_create(f);
	dma_fence_put(f);
	if(!fo)return -ENOMEM;
	int fd=fd_install(fo,0,0);
	if(fd<0)file_unref(fo);
	return fd;
}

static bool check_in_fence_timeout(media_session*session,file*ring,
	mm_struct*mm,uintn_t count_address){
	int fd=test_sync_fd(false);
	if(!check(fd>=0,"create an unsignalled in-fence"))return false;
	aux_media_sqe sqe={.opcode=AUX_MEDIA_OP_NOP,.generation=1,
		.flags=AUX_SQE_IN_FENCE,.in_fence_fd=fd,
		.user_data=0x4500000};
	int r=submit_sqe(session,ring,mm,count_address,&sqe);
	fd_close(fd);
	aux_media_cqe cqe;
	bool good=!r&&pop_cqe(session,&cqe)&&cqe.result==-ETIMEDOUT&&
		cqe.user_data==0x4500000;
	return check(good,"an in-fence timeout fails only its own job");
}

static int export_fence_fd(media_session*session,uint64_t seq){
	static uint8_t reply[256];
	static ipcbus_writer writer;
	const void*data;
	size_t len=0;
	int32_t status=0;
	ipcbus_khandle handles[1];
	size_t nhandles=0;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"seq");
	ipcbus_write_int(&writer,(int64_t)seq);
	ipcbus_write_map_end(&writer);
	int r=ipcbus_writer_finish(&writer,&data,&len);
	if(!r)r=ipcbus_kconn_call_handles(NULL,session->path,"ExportFence",
		data,len,NULL,0,reply,sizeof(reply),&len,&status,0,handles,1,
		&nhandles);
	ipcbus_writer_fini(&writer);
	if(r||status||nhandles!=1||!handles[0].file)return -1;
	int fd=fd_install(handles[0].file,0,FD_CLOEXEC);
	if(fd<0)file_unref(handles[0].file);
	return fd;
}

static media_job*hold_out_fence_job(media_session*session,file*ring,
	mm_struct*mm,uintn_t count_address,uint64_t user_data){
	aux_media_sqe sqe={.opcode=AUX_MEDIA_OP_DECODE,.generation=1,
		.flags=AUX_SQE_OUT_FENCE,.user_data=user_data};
	if(submit_sqe(session,ring,mm,count_address,&sqe))return NULL;
	selftest_wait_while(!__atomic_load_n(&held_ready,__ATOMIC_ACQUIRE))
		task_msleep(1);
	mutex_lock_uninterruptible(&held_lock);
	media_job*job=held_job;
	held_job=NULL;
	held_ready=false;
	mutex_unlock(&held_lock);
	return job;
}

static bool check_cross_session_fences(media_session*first,file*ring,
	mm_struct*mm,uintn_t count_address){
	const char*stage="create second session";
	static ipcbus_writer config_writer;
	static uint8_t reply[256];
	const void*config;
	size_t config_len=0;
	media_session*second=NULL;
	media_job*error_job=NULL,*pending_job=NULL;
	file*pending_file=NULL,*merged_file=NULL,*info_file=NULL;
	int error_fd=-1,pending_fd=-1,merged_fd=-1;
	intn_t ioctl_result=0;
	bool good=false;
	ipcbus_writer_init(&config_writer,NULL,0);
	ipcbus_write_map_begin(&config_writer);
	ipcbus_write_key(&config_writer,"codec");
	ipcbus_write_string(&config_writer,"test");
	ipcbus_write_key(&config_writer,"direction");
	ipcbus_write_string(&config_writer,"decode");
	ipcbus_write_map_end(&config_writer);
	int r=ipcbus_writer_finish(&config_writer,&config,&config_len);
	if(!r)r=media_session_create(test_dev,"test","decode",config,config_len,0,
		task_current()->pid,task_current()->tgid,mm,&second);
	ipcbus_writer_fini(&config_writer);
	if(r||!second)goto out;
	if(!check(first->fence_context!=second->fence_context,
		"sessions allocate distinct fence contexts"))goto out;
	stage="configure second session";
	{
		static ipcbus_writer configure_writer;
		const void*data;
		size_t len=0;
		int32_t status=0;
		build_generation_request(&configure_writer,&data,&len);
		r=ipcbus_kconn_call(NULL,second->path,"Configure",data,len,reply,
			sizeof(reply),&len,&status,0);
		ipcbus_writer_fini(&configure_writer);
		if(r||status)goto out;
	}
	stage="hold error job";
	error_job=hold_out_fence_job(first,ring,mm,count_address,0x4600100);
	if(!error_job||error_job->out_fd<0)goto out;
	stage="export error fence";
	error_fd=export_fence_fd(first,error_job->seq);
	if(error_fd<0)goto out;
	stage="complete error fence";
	uint64_t error_pts=error_job->sqe.pts;
	media_job_complete(error_job,-EIO,0,error_pts,AUX_MEDIA_SLOT_NONE,0,0);
	error_job=NULL;
	aux_media_cqe cqe;
	if(!pop_cqe(first,&cqe)||cqe.result!=-EIO)goto out;

	stage="hold pending job";
	pending_job=hold_out_fence_job(second,second->ring,mm,count_address,
		0x4600200);
	if(!pending_job||pending_job->out_fd<0)goto out;
	stage="export pending fence";
	pending_fd=export_fence_fd(second,pending_job->seq);
	if(pending_fd<0)goto out;
	pending_file=fd_get(pending_fd);
	if(!pending_file)goto out;
	stage="merge fences";
	struct sync_merge_data merge={.fd2=error_fd,.name="media-sessions"};
	if(mm_copy_to_user(mm,count_address,&merge,sizeof(merge))||
		file_ioctl(pending_file,SYNC_IOC_MERGE,count_address,mm,
			&ioctl_result)||
		mm_copy_from_user(mm,&merge,count_address,sizeof(merge)))goto out;
	merged_fd=merge.fence;
	merged_file=fd_get(merged_fd);
	if(!merged_file)goto out;
	info_file=fd_get(merged_fd);
	if(!info_file)goto out;
	stage="inspect merged fence";
	struct sync_file_info info={0};
	if(mm_copy_to_user(mm,count_address,&info,sizeof(info))||
		file_ioctl(info_file,SYNC_IOC_FILE_INFO,count_address,mm,
			&ioctl_result)||
		mm_copy_from_user(mm,&info,count_address,sizeof(info))||
		info.num_fences!=2||sync_file_status(merged_file)!=0)goto out;
	stage="complete pending fence";
	uint64_t pending_pts=pending_job->sqe.pts;
	media_job_complete(pending_job,0,0,pending_pts,AUX_MEDIA_SLOT_NONE,0,0);
	pending_job=NULL;
	if(!pop_cqe(second,&cqe)||cqe.result||sync_file_status(merged_file)!=-EIO)
		goto out;
	good=true;
out:
	if(!good)log_error("FAIL: media-core: cross-session fence stopped at %s: r=%d errno=%d",stage,r,errno);
	if(error_job)media_job_complete(error_job,-ECANCELED,0,
		error_job->sqe.pts,AUX_MEDIA_SLOT_NONE,0,0);
	if(pending_job)media_job_complete(pending_job,-ECANCELED,0,
		pending_job->sqe.pts,AUX_MEDIA_SLOT_NONE,0,0);
	file_unref(pending_file);
	file_unref(merged_file);
	file_unref(info_file);
	if(error_fd>=0)fd_close(error_fd);
	if(pending_fd>=0)fd_close(pending_fd);
	if(merged_fd>=0)fd_close(merged_fd);
	if(second){
		media_session_close(second);
		media_session_put(second);
	}
	return check(good,"fences from two media sessions keep both job states");
}

static bool check_out_fence(media_session*session,file*ring,mm_struct*mm,
	uintn_t count_address){
	static uint8_t reply[256];
	static ipcbus_writer writer;
	aux_media_sqe sqe={.opcode=AUX_MEDIA_OP_DECODE,.generation=1,
		.flags=AUX_SQE_OUT_FENCE,.user_data=0x4600000};
	int r=submit_sqe(session,ring,mm,count_address,&sqe);
	if(!check(!r,"submit a job with an out-fence"))return false;
	selftest_wait_while(!__atomic_load_n(&held_ready,__ATOMIC_ACQUIRE))
		task_msleep(1);
	log_info("media-core: drain test holds predecessor");
	mutex_lock_uninterruptible(&held_lock);
	media_job*job=held_job;
	held_job=NULL;
	held_ready=false;
	mutex_unlock(&held_lock);
	if(!check(job&&job->out_fd>=0,"the out-fence is installed at accept"))
		return false;
	int32_t meta_fd=-1;
	memcpy(&meta_fd,(uint8_t*)session->meta+AUX_MEDIA_FENCE_OFFSET(job->seq),
		sizeof(meta_fd));
	file*accepted=fd_get(job->out_fd);
	bool good=meta_fd==job->out_fd&&accepted&&
		sync_file_status(accepted)==0;
	uint64_t seq=job->seq;
	int out_fd=job->out_fd;
	uint64_t pts=job->sqe.pts;
	if(good){
		ipcbus_writer_init(&writer,NULL,0);
		ipcbus_write_map_begin(&writer);
		ipcbus_write_key(&writer,"seq");
		ipcbus_write_int(&writer,seq);
		ipcbus_write_map_end(&writer);
		const void*data;
		size_t len=0;
		int32_t status=0;
		ipcbus_khandle handles[1];
		size_t nhandles=0;
		int er=ipcbus_writer_finish(&writer,&data,&len);
		if(!er)er=ipcbus_kconn_call_handles(NULL,session->path,
			"ExportFence",data,len,NULL,0,reply,sizeof(reply),&len,
			&status,0,handles,1,&nhandles);
		ipcbus_writer_fini(&writer);
		good=!er&&!status&&nhandles==1&&handles[0].file&&
			sync_file_status(handles[0].file)==0;
		if(nhandles)file_unref(handles[0].file);
	}
	media_job_complete(job,0,0,pts,AUX_MEDIA_SLOT_NONE,0,0);
	aux_media_cqe cqe;
	bool reaped=pop_cqe(session,&cqe);
	good=good&&reaped&&!cqe.result&&(uint32_t)out_fd==cqe.aux32&&
		accepted&&sync_file_status(accepted)==1;
	if(accepted)file_unref(accepted);
	fd_close(out_fd);
	good=check(good,"out-fence signals at completion and exports by timeline")&&good;
	return check_cross_session_fences(session,ring,mm,count_address)&&good;
}

static bool flush_now(media_session*session){
	static uint8_t reply[128];
	static ipcbus_writer writer;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_map_end(&writer);
	const void*data;
	size_t len=0;
	int32_t status=0;
	int r=ipcbus_writer_finish(&writer,&data,&len);
	if(!r)r=ipcbus_kconn_call(NULL,session->path,"Flush",data,len,
		reply,sizeof(reply),&len,&status,0);
	ipcbus_writer_fini(&writer);
	return !r&&!status;
}

static bool check_drain_and_flush(media_session*session,file*ring,
	mm_struct*mm,uintn_t count_address){
	aux_media_sqe first={.opcode=AUX_MEDIA_OP_DECODE,.generation=1,
		.user_data=0x4700000};
	if(!check(!submit_sqe(session,ring,mm,count_address,&first),
		"submit the in-flight drain predecessor"))return false;
	selftest_wait_while(!__atomic_load_n(&held_ready,__ATOMIC_ACQUIRE))
		task_msleep(1);
	aux_media_sqe drain={.opcode=AUX_MEDIA_OP_DRAIN,.generation=1,
		.user_data=0x4700001};
	if(!check(!submit_sqe(session,ring,mm,count_address,&drain),
		"queue DRAIN behind the in-flight job"))return false;
	for(unsigned i=0;i<256;i++){
		if(session->active_jobs==2&&!session->queued)break;
		task_msleep(1);
	}
	if(!check(session->active_jobs==2&&!session->queued,
		"the worker reaches DRAIN before the next submit"))return false;
	log_info("media-core: drain test waiting worker");
	aux_media_sqe queued={.opcode=AUX_MEDIA_OP_DECODE,.generation=1,
		.user_data=0x4700002};
	check(!submit_sqe(session,ring,mm,count_address,&queued),
		"queue a job while DRAIN waits");
	log_info("media-core: drain test queued victim");
	check(flush_now(session),"Flush accepts the cancellation");
	log_info("media-core: drain test flushed victim");
	aux_media_cqe cqe;
	bool cancelled=false;
	for(unsigned i=0;i<128&&!cancelled;i++)
		if(pop_cqe(session,&cqe))cancelled=cqe.result==-ECANCELED&&
			cqe.user_data==0x4700002;
		else task_msleep(1);
	mutex_lock_uninterruptible(&held_lock);
	media_job*job=held_job;
	held_job=NULL;
	held_ready=false;
	mutex_unlock(&held_lock);
	if(job)media_job_complete(job,0,0,job->sqe.pts,
		AUX_MEDIA_SLOT_NONE,0,0);
	log_info("media-core: drain test retired predecessor");
	bool first_done=false,drain_done=false;
	for(unsigned i=0;i<256&&!drain_done;i++){
		if(!pop_cqe(session,&cqe)){task_msleep(1);continue;}
		if(cqe.user_data==0x4700000&&!cqe.result)first_done=true;
		if(cqe.user_data==0x4700001&&!cqe.result&&
		   cqe.flags==AUX_CQE_EOS)drain_done=true;
	}
	return check(cancelled&&first_done&&drain_done,
		"Flush cancels queued work and DRAIN ends with one EOS");
}

static bool check_death_reclaim(media_device*device){
	static uint8_t reply_buffer[512];
	static ipcbus_writer writer;
	ipcbus_kconn*conn=NULL;
	if(!ipcbus_kconn_create(0,&conn))return false;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"codec");ipcbus_write_string(&writer,"test");
	ipcbus_write_key(&writer,"direction");
	ipcbus_write_string(&writer,"decode");
	ipcbus_write_map_end(&writer);
	const void*data;
	size_t len=0;
	int32_t status=0;
	ipcbus_khandle handles[1];
	size_t nhandles=0;
	int r=ipcbus_writer_finish(&writer,&data,&len);
	if(!r)r=ipcbus_kconn_call_handles(conn,device->path,"CreateSession",
		data,len,NULL,0,reply_buffer,sizeof(reply_buffer),&len,&status,0,
		handles,1,&nhandles);
	ipcbus_writer_fini(&writer);
	if(!r&&!status&&nhandles)file_unref(handles[0].file);
	ipcbus_kconn_destroy(conn);
	bool reclaimed=false;
	for(unsigned i=0;i<1024;i++){
		mutex_lock_uninterruptible(&device->lock);
		reclaimed=device->nsessions==0;
		mutex_unlock(&device->lock);
		if(reclaimed)break;
		task_msleep(1);
	}
	return check(!r&&!status&&nhandles&&reclaimed,
		"owner bus death closes and reclaims its session");
}

typedef struct create_try{
	const char*path;
	const void*data;
	size_t len;
	int result;
	completion done;
}create_try;

static int create_worker(void*priv){
	static uint8_t reply[512];
	create_try*t=priv;
	ipcbus_khandle handles[1];
	size_t len=0,nhandles=0;
	int status=0;
	int r=ipcbus_kconn_call_handles(NULL,t->path,"CreateSession",t->data,
		t->len,NULL,0,reply,sizeof(reply),&len,&status,0,handles,1,&nhandles);
	if(!r&&nhandles)file_unref(handles[0].file);
	t->result=r?r:status<0?-status:status;
	complete(&t->done);
	return 0;
}

/* CreateSession with pad bytes of extra settings, on its own task: a call that never returns is left behind. */
static bool create_returns(media_device*device,size_t pad,int want){
	static create_try t;
	static ipcbus_writer writer;
	char*fill=zalloc(pad+1);
	const void*data;
	size_t len=0;
	if(!fill)return false;
	memset(fill,'x',pad);
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"codec");ipcbus_write_string(&writer,"test");
	ipcbus_write_key(&writer,"direction");
	ipcbus_write_string(&writer,"decode");
	ipcbus_write_key(&writer,"pad");ipcbus_write_string(&writer,fill);
	ipcbus_write_map_end(&writer);
	free(fill);
	if(ipcbus_writer_finish(&writer,&data,&len))return false;
	t=(create_try){.path=device->path,.data=data,.len=len};
	completion_init(&t.done,"media-create");
	task*worker=task_create_kernel("media-create",create_worker,&t);
	if(!worker||task_start(worker))return false;
	if(wait_for_completion_timeout(&t.done,5000))return false;
	ipcbus_writer_fini(&writer);
	return t.result==want;
}

static unsigned session_count(media_device*device){
	mutex_lock_uninterruptible(&device->lock);
	unsigned n=device->nsessions;
	mutex_unlock(&device->lock);
	return n;
}

/* Closes the ring just returned, then calls Close: what that call returned. Runs as user_create's caller. */
static intn_t user_close_ringless(mm_struct*mm,int bus,uintn_t base,const struct ipcbus_call_args*created){
	static uint8_t reply[512];
	static const uint8_t empty[]={};
	int ring=-1;
	if(created->reply_len>sizeof(reply)||mm_copy_from_user(mm,reply,base+PAGE_SIZE,created->reply_len)||
	   mm_copy_from_user(mm,&ring,base+2048,sizeof(ring)))return -EFAULT;
	const char*path=ipcbus_view_string(ipcbus_view_get(ipcbus_view_root(reply,created->reply_len,NULL),"path"),NULL);
	if(!path||mm_copy_to_user(mm,base+3072,path,strlen(path)+1)||mm_copy_to_user(mm,base+256,"Close",6)||
	   mm_copy_to_user(mm,base+512,empty,sizeof(empty)))return -EFAULT;
	struct ipcbus_call_args args={
		.path=base+3072,.name=base+256,.data=base+512,.len=sizeof(empty),
		.reply=base+PAGE_SIZE,.reply_cap=512,
	};
	if(fd_close(ring)||mm_copy_to_user(mm,base+1024,&args,sizeof(args)))return -EBADF;
	intn_t result=syscall_dispatch(SYS_ipcbus_call,(uintn_t)bus,base+1024,0,0,0,0);
	if(!result&&!mm_copy_from_user(mm,&args,base+1024,sizeof(args)))result=args.status;
	return result;
}

/* CreateSession as a user process calls it, with room for fds descriptors: what the call returned. */
static intn_t user_create(media_device*device,uint32_t fds,bool close_ringless){
	task*caller=task_current();
	mm_struct*old_mm=caller->mm,*mm=mm_new();
	fd_table*old_files=caller->files,*table=fdtable_new();
	const uintn_t base=0x52000000;
	static ipcbus_writer writer;
	const void*data;
	size_t len=0;
	intn_t result=0;
	int bus=-1;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"codec");ipcbus_write_string(&writer,"test");
	ipcbus_write_key(&writer,"direction");
	ipcbus_write_string(&writer,"decode");
	ipcbus_write_map_end(&writer);
	if(mm&&table&&!ipcbus_writer_finish(&writer,&data,&len)&&
	   !mm_map_area(mm,base,2*PAGE_SIZE,PROT_READ|PROT_WRITE,
		MAP_PRIVATE|MAP_ANONYMOUS,NULL,0)&&
	   !mm_copy_to_user(mm,base,device->path,strlen(device->path)+1)&&
	   !mm_copy_to_user(mm,base+256,"CreateSession",14)&&
	   !mm_copy_to_user(mm,base+512,data,len)){
		struct ipcbus_call_args args={
			.path=base,.name=base+256,.data=base+512,.len=(uint32_t)len,
			.reply=base+PAGE_SIZE,.reply_cap=512,.reply_fds=base+2048,.reply_fds_cap=fds,
		};
		caller->mm=mm;
		caller->files=table;
		bus=(int)syscall_dispatch(SYS_ipcbus_create,0,0,0,0,0,0);
		if(bus>=0&&!mm_copy_to_user(mm,base+1024,&args,sizeof(args))){
			result=syscall_dispatch(SYS_ipcbus_call,(uintn_t)bus,base+1024,0,0,0,0);
			/* The method's own refusal is the call's status. */
			if(!result&&!mm_copy_from_user(mm,&args,base+1024,sizeof(args)))result=args.status;
			if(!result&&close_ringless)result=user_close_ringless(mm,bus,base,&args);
		}
		if(bus>=0)fd_close(bus);
		caller->mm=old_mm;
		caller->files=old_files;
	}
	ipcbus_writer_fini(&writer);
	if(table)fdtable_unref(table);
	if(mm)mm_unref(mm);
	return result;
}

extern void(*media_test_create_hook)(media_session*session,unsigned stage);
static unsigned close_stage,refs_after_close;
static media_session*closed_session;

/* Another thread's Close, or a removal, while CreateSession has not answered yet. */
static void close_created(media_session*session,unsigned stage){
	if(stage!=close_stage)return;
	media_test_create_hook=NULL;
	media_session_close(session);
	/* The creator's reference keeps it: hold one more to look at what CreateSession left. */
	refs_after_close=__atomic_load_n(&session->refs,__ATOMIC_ACQUIRE);
	if(refs_after_close){
		media_session_get(session);
		closed_session=session;
	}
}

static void check_closed_in_create(media_device*device,unsigned stage){
	close_stage=stage;
	refs_after_close=0;
	closed_session=NULL;
	media_test_create_hook=close_created;
	intn_t result=user_create(device,1,false);
	media_test_create_hook=NULL;
	check(result==-ECANCELED&&refs_after_close&&!session_count(device),stage?
		"a Close after the ring is held cancels CreateSession":"a Close once published cancels CreateSession");
	check(closed_session&&!closed_session->bus_watch,"and no watch of the caller's bus stays behind");
	media_session_put(closed_session);
}

/* A CreateSession that fails must return and give its session back. */
static void check_create_failures(void){
	media_device_desc desc=test_desc;
	media_device*device=NULL;
	desc.name="mediatest2";
	desc.max_sessions=1;
	if(media_device_register(&desc,&device)){
		check(false,"register a device to fail on");
		return;
	}
	if(!check(create_returns(device,IPCBUS_PROPERTY_MAX,E2BIG)&&
		!session_count(device),"settings too large for Config are refused, no session kept"))return;
	media_test_fail_objects(true);
	bool good=create_returns(device,0,ENOMEM);
	media_test_fail_objects(false);
	if(!check(good&&!session_count(device),"a session whose worker never ran closes"))return;
	check(user_create(device,0,false)==-EMSGSIZE&&!session_count(device),"a refused reply closes the new session once");
	check_closed_in_create(device,0);
	check_closed_in_create(device,1);
	check(create_returns(device,0,0),"and the slot is free for the next one");
	media_device_unregister(device);
}

/* A CreateSession that fails before the session holds its caller's address space drops no reference to it. */
static void check_create_keeps_mm(media_device*device){
	static ipcbus_writer writer;
	media_session*session=NULL;
	mm_struct*mm=mm_new();
	const void*data;
	size_t len=0;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"codec");ipcbus_write_string(&writer,"test");
	ipcbus_write_map_end(&writer);
	if(!check(mm&&mm_ref(mm)&&!ipcbus_writer_finish(&writer,&data,&len),"an address space to fail with"))return;
	int refs=__atomic_load_n(&mm->refcnt,__ATOMIC_ACQUIRE);
	media_test_fail_ring(true);
	int r=media_session_create(device,"test","decode",data,len,0,
		task_current()->pid,task_current()->tgid,mm,&session);
	media_test_fail_ring(false);
	int after=__atomic_load_n(&mm->refcnt,__ATOMIC_ACQUIRE);
	check(r==ENOMEM&&!session&&after==refs,"a create that fails for its ring keeps the caller's address space");
	ipcbus_writer_fini(&writer);
	mm_unref(mm);
	if(after==refs)mm_unref(mm);
}

typedef struct close_try{
	media_device*device;
	intn_t result;
	completion done;
}close_try;

static int close_ringless_worker(void*priv){
	close_try*t=priv;
	t->result=user_create(t->device,1,true);
	complete(&t->done);
	return 0;
}

/* Close called with the ring already closed holds the last reference: it must still return. */
static void check_close_without_ring(void){
	static close_try t;
	static uint8_t value[1024];
	media_device_desc desc=test_desc;
	char path[192];
	size_t len=0;
	desc.name="mediatest3";
	desc.max_sessions=1;
	t=(close_try){0};
	if(media_device_register(&desc,&t.device)){
		check(false,"register a device to close on");
		return;
	}
	completion_init(&t.done,"media-close-ringless");
	task*worker=task_create_kernel("media-ringless",close_ringless_worker,&t);
	if(!check(worker&&!task_start(worker),"start a caller of Close"))return;
	/* A Close that waits for itself stays: the device is left behind with it. */
	if(!check(!wait_for_completion_timeout(&t.done,5000),"Close returns when the ring went first"))return;
	snprintf(path,sizeof(path),"%s/sessions/1",t.device->path);
	selftest_wait_while(!ipcbus_kproperty_get(path,"State",value,sizeof(value),&len,NULL))task_msleep(1);
	check(!t.result&&!session_count(t.device),"and closes the session, whose objects then go");
	check(create_returns(t.device,0,0),"and the slot is free for the next one");
	media_device_unregister(t.device);
}

static bool unregister_done;

static int close_worker(void*priv){
	media_session_close(priv);
	return 0;
}

static int unregister_worker(void*priv){
	media_device_unregister(priv);
	__atomic_store_n(&unregister_done,true,__ATOMIC_RELEASE);
	return 0;
}

/* The driver's data goes when unregister returns: nothing may use it by then. */
static bool check_unregister_waits(void){
	static uint8_t value[1024];
	static ipcbus_writer writer;
	media_device_desc desc=test_desc;
	media_device*device=NULL;
	media_session*session=NULL;
	task *closer=NULL,*remover=NULL;
	const void*data;
	size_t len=0;
	bool good;
	desc.name="mediatest1";
	if(media_device_register(&desc,&device))
		return check(false,"register a device to take away");
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"codec");ipcbus_write_string(&writer,"test");
	ipcbus_write_map_end(&writer);
	good=!ipcbus_writer_finish(&writer,&data,&len)&&
		!media_session_create(device,"test","decode",data,len,0,
			task_current()->pid,task_current()->tgid,NULL,&session);
	ipcbus_writer_fini(&writer);
	if(!good){
		media_device_unregister(device);
		return check(false,"open a session to take away");
	}
	completion_init(&close_entered,"media-close-entered");
	completion_init(&close_release,"media-close-release");
	__atomic_store_n(&unregister_done,false,__ATOMIC_RELEASE);
	__atomic_store_n(&close_held,true,__ATOMIC_RELEASE);
	closer=task_create_kernel_ex("media-close",close_worker,session,
		TASK_PRIORITY_DEFAULT,false);
	PANIC_IF(!closer||task_start(closer),"media-core: cannot start a close");
	wait_for_completion(&close_entered);
	__atomic_store_n(&close_held,false,__ATOMIC_RELEASE);
	remover=task_create_kernel_ex("media-remove",unregister_worker,device,
		TASK_PRIORITY_DEFAULT,false);
	PANIC_IF(!remover||task_start(remover),
		"media-core: cannot start an unregister");
	selftest_wait_while(!ipcbus_kproperty_get("/kernel/media/mediatest1",
		"Info",value,sizeof(value),&len,NULL))task_msleep(1);
	task_msleep(20);
	good=!__atomic_load_n(&unregister_done,__ATOMIC_ACQUIRE);
	complete(&close_release);
	PANIC_IF(task_join(closer,NULL)||task_join(remover,NULL),
		"media-core: cannot join the unregister test");
	media_session_put(session);
	return check(good&&__atomic_load_n(&unregister_done,__ATOMIC_ACQUIRE),
		"unregister waits for a close that is in the driver");
}

static bool check_global_session_limit(media_device*device){
	enum{MEDIA_TEST_GLOBAL_SESSIONS=4,MEDIA_TEST_MAX_OPEN=8};
	static ipcbus_writer writer;
	media_session*sessions[MEDIA_TEST_MAX_OPEN]={0};
	const void*data;
	size_t len=0;
	unsigned opened=0;
	int last=0;
	uint32_t max_sessions=device->desc.max_sessions;
	device->desc.max_sessions=MEDIA_TEST_MAX_OPEN;
	media_test_set_limits(MEDIA_TEST_GLOBAL_SESSIONS,
		MEDIA_GLOBAL_BUFFER_BYTES_MAX,MEDIA_GLOBAL_PARAM_BYTES_MAX);
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"codec");ipcbus_write_string(&writer,"test");
	ipcbus_write_key(&writer,"direction");ipcbus_write_string(&writer,
		"decode");
	ipcbus_write_map_end(&writer);
	last=ipcbus_writer_finish(&writer,&data,&len);
	for(unsigned i=0;!last&&i<MEDIA_TEST_MAX_OPEN;i++){
		last=media_session_create(device,"test","decode",data,len,0,
			task_current()->pid,task_current()->tgid,NULL,&sessions[i]);
		if(!last)opened++;
	}
	for(unsigned i=0;i<opened;i++){
		media_session_close(sessions[i]);
		media_session_put(sessions[i]);
	}
	ipcbus_writer_fini(&writer);
	device->desc.max_sessions=max_sessions;
	media_test_set_limits(MEDIA_GLOBAL_SESSIONS_MAX,
		MEDIA_GLOBAL_BUFFER_BYTES_MAX,MEDIA_GLOBAL_PARAM_BYTES_MAX);
	return check(opened==MEDIA_TEST_GLOBAL_SESSIONS&&last==EBUSY,
		"the global session limit rejects the next session");
}

static bool check_account_limits(media_session*session,file*ring,
	mm_struct*mm,uintn_t count_address){
	file*slot=NULL;
	int32_t status=0;
	bool good=check(!shmem_file_create("media-limit-slot",PAGE_SIZE,
		FILE_READ|FILE_WRITE,&slot),"create an accounting test slot");
	if(good){
		media_test_set_limits(MEDIA_GLOBAL_SESSIONS_MAX,PAGE_SIZE-1,
			MEDIA_GLOBAL_PARAM_BYTES_MAX);
		int r=register_slot_file(session,slot,65,PAGE_SIZE,&status);
		good=!r&&status==-ENOSPC&&!session->slots[65].registered;
	}
	media_test_set_limits(MEDIA_GLOBAL_SESSIONS_MAX,
		MEDIA_GLOBAL_BUFFER_BYTES_MAX,0);
	aux_media_sqe sqe={.opcode=AUX_MEDIA_OP_DECODE,.generation=1,
		.param_size=1,.user_data=0x4900000};
	int r=submit_sqe(session,ring,mm,count_address,&sqe);
	aux_media_cqe cqe={0};
	bool param=!r&&pop_cqe(session,&cqe)&&cqe.result==-ENOMEM&&
		cqe.user_data==0x4900000;
	media_test_set_limits(MEDIA_GLOBAL_SESSIONS_MAX,
		MEDIA_GLOBAL_BUFFER_BYTES_MAX,MEDIA_GLOBAL_PARAM_BYTES_MAX);
	file_unref(slot);
	return check(good&&param,
		"global shmem and parameter limits reject excess work");
}

/* The test device's State: its power and error. */
static bool device_state(const char*power,int64_t error){
	static uint8_t value[256];
	ipcbus_view view;
	const char*p;
	int64_t e=1;
	if(property_get("/kernel/media/mediatest0","State",value,sizeof(value),&view))return false;
	p=ipcbus_view_string(ipcbus_view_get(view,"power"),NULL);
	return p&&!strcmp(p,power)&&ipcbus_view_int(ipcbus_view_get(view,"error"),&e)&&e==error;
}

/* The device events queued now, as a comma list of type or type:error; empty for none. */
static void device_events(ipcbus_kconn*conn,char*out,size_t cap){
	struct ipcbus_recv_ent entries[8];
	uint32_t handles[8];
	size_t count=0,released=0;
	out[0]=0;
	if(ipcbus_kconn_recv(conn,NULL,0,entries,ARRAY_SIZE(entries),100,&count))return;
	for(size_t i=0;i<count;i++){
		ipcbus_view value=ipcbus_kconn_value(conn,&entries[i]);
		const char*type=ipcbus_view_string(ipcbus_view_get(value,"type"),NULL);
		int64_t error=0;
		if(entries[i].handle)handles[released++]=entries[i].handle;
		if(!type)continue;
		if(out[0])strlcat(out,",",cap);
		strlcat(out,type,cap);
		if(ipcbus_view_int(ipcbus_view_get(value,"error"),&error)){
			char number[24];
			snprintf(number,sizeof(number),":%lld",(long long)error);
			strlcat(out,number,cap);
		}
	}
	if(released)ipcbus_kconn_recv(conn,handles,released,NULL,0,0,&released);
}

/* Media design §6.1: a device's power on State, its firmware crash and recovery on Events. */
static void device_power_tests(void){
	ipcbus_kconn*conn=NULL;
	ipcbus_ksub*sub=NULL;
	char events[128];
	if(!check(!ipcbus_kconn_create(0,&conn)&&!ipcbus_kconn_subscribe(conn,"/kernel/media/mediatest0","Events",9,&sub),
		"subscribe to the device events"))goto out;
	media_device_recovering(test_dev,ETIMEDOUT);
	check(device_state("recovering",-ETIMEDOUT),"a device whose firmware crashed is recovering, with the error");
	device_events(conn,events,sizeof(events));
	check(!strcmp(events,"FirmwareCrashed:-110"),"and posts FirmwareCrashed with the error");
	media_device_recover(test_dev);
	check(device_state("on",0),"recovered it is on, without an error");
	device_events(conn,events,sizeof(events));
	check(!strcmp(events,"Recovered"),"and posts Recovered");
	media_device_recover(test_dev);
	device_events(conn,events,sizeof(events));
	check(device_state("on",0)&&!events[0],"recovering a device that is on posts nothing");
	media_device_fail(test_dev,EIO);
	device_events(conn,events,sizeof(events));
	check(device_state("failed",-EIO)&&!events[0],"a failed device is failed, on State only");
	media_device_recover(test_dev);
	device_events(conn,events,sizeof(events));
	check(device_state("on",0)&&!strcmp(events,"Recovered"),"and posts Recovered when it is back");
	/* Review G1-2: a crash always carries an errno; one without is EIO. */
	media_device_recovering(test_dev,0);
	device_events(conn,events,sizeof(events));
	check(device_state("recovering",-EIO)&&!strcmp(events,"FirmwareCrashed:-5"),"a crash without an errno is EIO, on State and Events");
	media_device_recover(test_dev);
	device_events(conn,events,sizeof(events));
	check(device_state("on",0)&&!strcmp(events,"Recovered"),"and recovers as any other");
out:
	if(sub)ipcbus_ksub_destroy(sub);
	if(conn)ipcbus_kconn_destroy(conn);
}

static int selftest_run(void){
	static uint8_t property_value[16384];
	static uint8_t reply[4096];
	ipcbus_view view;
	ipcbus_kconn*watch_conn=NULL;
	ipcbus_kconn*intruder=NULL;
	ipcbus_ksub*watch_sub=NULL;
	media_session*session=NULL;
	file*ring=NULL;
	mm_struct*mm=NULL;
	fd_table*files=NULL,*old_files=NULL;
	uintn_t user_ring=0x54000000,count_address=0x54100000;
	int r=media_device_register(&test_desc,&test_dev);
	if(!check(!r,"register the test media device"))goto out;
	if(!check(!ipcbus_kconn_create(0,&watch_conn),"create a media device watcher"))
		goto out;
	if(!check(!ipcbus_kconn_create(0,&intruder),
		"create an unrelated ipcbus bus"))goto out;
	check(!ipcbus_kconn_watch(watch_conn,"/kernel/media","Devices",1,
		&watch_sub),"watch the media device list");
	{
		struct ipcbus_recv_ent entries[4];
		uint32_t handles[4];
		size_t count=0,released=0;
		int wr=ipcbus_kconn_recv(watch_conn,NULL,0,entries,
			ARRAY_SIZE(entries),100,&count);
		bool seen=false;
		for(size_t i=0;!wr&&i<count;i++){
			if(entries[i].handle)handles[released++]=entries[i].handle;
			ipcbus_view value=ipcbus_kconn_value(watch_conn,&entries[i]);
			if(array_contains_string(value,"/kernel/media/mediatest0"))
				seen=true;
		}
		check(!wr&&count>=2&&seen,
			"the media device watch reports registration");
		if(released)ipcbus_kconn_recv(watch_conn,handles,released,NULL,0,0,
			&released);
	}
	check(!property_get("/kernel/media","Devices",property_value,
		sizeof(property_value),&view)&&
		array_contains_string(view,"/kernel/media/mediatest0"),
		"Devices lists the registered media device");
	int64_t version=0;
	check(!property_get("/kernel/media","Version",property_value,
		sizeof(property_value),&view)&&ipcbus_view_int(view,&version)&&
		version==AUX_MEDIA_ABI_VERSION,"Version property reports ABI 1");
	check(!property_get("/kernel/media/mediatest0","Info",property_value,
		sizeof(property_value),&view)&&ipcbus_view_type(view)==IPCBUS_TYPE_MAP,
		"Info property is a map");
	check(!property_get("/kernel/media/mediatest0","Capabilities",
		property_value,sizeof(property_value),&view)&&
		ipcbus_view_type(view)==IPCBUS_TYPE_ARRAY&&
		ipcbus_view_count(view)==1,"Capabilities property lists one codec");
	check(!property_get("/kernel/media/mediatest0","State",property_value,
		sizeof(property_value),&view)&&ipcbus_view_type(view)==IPCBUS_TYPE_MAP,
		"State property is a map");
	device_power_tests();
	static ipcbus_writer w;
	const void*data;
	size_t len;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"codec");ipcbus_write_string(&w,"test");
	ipcbus_write_key(&w,"direction");ipcbus_write_string(&w,"decode");
	ipcbus_write_key(&w,"width");ipcbus_write_int(&w,64);
	ipcbus_write_key(&w,"height");ipcbus_write_int(&w,64);
	ipcbus_write_key(&w,"in_fence_timeout_ms");ipcbus_write_int(&w,50);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	ipcbus_khandle handles[1];
	size_t handle_count=0;
	int32_t status=0;
	if(!r)r=ipcbus_kconn_call_handles(NULL,"/kernel/media/mediatest0",
		"CreateSession",data,len,NULL,0,reply,sizeof(reply),&len,&status,0,
		handles,1,&handle_count);
	ipcbus_writer_fini(&w);
	check(!r&&!status&&handle_count==1&&handles[0].file,
		"CreateSession returns a ring descriptor");
	if(r||status||!handle_count||!handles[0].file)goto out;
	ring=file_ref(handles[0].file);
	file_unref(handles[0].file);
	view=ipcbus_view_root(reply,len,NULL);
	session=test_dev->sessions;
	check(view.at&&ipcbus_view_type(view)==IPCBUS_TYPE_MAP&&session&&
		session->ring==ring,"CreateSession answer matches the session ring");
	check_media_method_restriction(session);
	check_session_owner(intruder,session);
	mm=mm_new();
	if(!check(mm!=NULL,"create an address space for the ring"))goto out;
	files=fdtable_new();
	if(!check(files!=NULL,"create a descriptor table for fences"))goto out;
	old_files=task_current()->files;
	task_current()->files=files;
	count_address=user_ring+session->ring_size+PAGE_SIZE;
	check(!mm_map_area(mm,count_address,PAGE_SIZE,VM_READ|VM_WRITE,
		VM_SHARED,NULL,0),"map the doorbell count page");
	if(r)goto out;
	check(session->hdr->magic==AUX_MEDIA_RING_MAGIC&&
		session->hdr->abi_version==AUX_MEDIA_ABI_VERSION&&
		session->hdr->hdr_size==AUX_MEDIA_HDR_SIZE&&
		session->hdr->sqe_size==AUX_MEDIA_SQE_SIZE&&
		session->hdr->cqe_size==AUX_MEDIA_CQE_SIZE&&
		session->hdr->sq_entries==AUX_MEDIA_SQ_ENTRIES_DEFAULT&&
		session->hdr->cq_entries==AUX_MEDIA_CQ_ENTRIES_DEFAULT,
		"ring header reports the ABI geometry");
	{
		static ipcbus_writer cw;
		const void*request;
		size_t request_len;
		build_generation_request(&cw,&request,&request_len);
		int cr=ipcbus_kconn_call(NULL,session->path,"Configure",request,
			request_len,reply,sizeof(reply),&len,&status,0);
		ipcbus_writer_fini(&cw);
		check(!cr&&!status,"Configure moves the session to RUNNING");
	}
	r=ring_nop_batch(session,ring,mm,count_address,1,0x1000);
	bool poll_ready=file_poll(ring,NULL)==POLLIN;
	check(!r&&reap_nop(session,1,0x1000),"one NOP round trip completes");
	check(poll_ready,"ring poll reports completion");
	check_ring_geometry_trust(session,ring,mm,count_address);
	check_in_fence_timeout(session,ring,mm,count_address);
	/* A power-of-two ring distinguishes empty by keeping one entry free. */
	unsigned batches=1000000/63;
	for(unsigned i=0;i<batches;i++){
		r=ring_nop_batch(session,ring,mm,count_address,63,
			(uint64_t)i*63);
		if(r||!reap_nop(session,63,(uint64_t)i*63)){
			log_error("media: NOP batch %u failed: %d dropped=%u",i,r,
				session->hdr->dropped_events);
			break;
		}
	}
	if(!r){
		unsigned remaining=1000000-batches*63;
		uint64_t base=(uint64_t)batches*63;
		r=ring_nop_batch(session,ring,mm,count_address,remaining,base);
		if(!r&&!reap_nop(session,remaining,base))r=EIO;
	}
	check(!r&&session->hdr->dropped_events==0,
		"one million NOP round trips lose no events");
	r=0;
	for(unsigned i=0;i<4;i++){
		r=ring_nop_batch(session,ring,mm,count_address,62,
			(uint64_t)0x2000000+i*62);
		if(r)break;
	}
	check(!r&&session->hdr->dropped_events==0,
		"credit exhaustion leaves dropped events at zero");
	if(!r){
		aux_media_sqe sqe={.opcode=AUX_MEDIA_OP_NOP,.generation=1};
		r=submit_sqe(session,ring,mm,count_address,&sqe);
	}
	check(r==EBUSY,"a full completion queue rejects the doorbell with EBUSY");
	check(reap_nop_set(session,248,0x2000000),
		"the full completion queue contains every credit consumer");
	check(!retry_pending(session,ring,mm,count_address)&&
		reap_cqe(session,0,0,0),
		"a rejected doorbell leaves its SQE pending for the next ring");
	worker_ctx contexts[4];
	task*workers[4]={NULL};
	bool started[4]={false};
	for(unsigned i=0;i<4;i++){
		contexts[i]=(worker_ctx){.session=session,.ring=ring,.mm=mm,
			.count_address=count_address,
			.user_data_base=0x3000000+(uint64_t)i*16};
		workers[i]=task_create_kernel_ex("media-worker",worker_submit,
			&contexts[i],TASK_PRIORITY_DEFAULT,false);
		if(!workers[i]){r=ENOMEM;break;}
		if((r=task_start(workers[i])))break;
		started[i]=true;
	}
	for(unsigned i=0;i<4;i++)if(workers[i]){
		if(started[i]){
			int code=0;
			int joined=selftest_task_join(workers[i],&code);
			if(!r)r=joined?:code;
		}else{
			task_free(workers[i]);
		}
		workers[i]=NULL;
	}
	check(!r&&reap_nop_set(session,64,0x3000000)&&
		session->hdr->dropped_events==0,
		"four concurrent submitters keep the completion queue exact");
	file*slot=NULL;
	check(!shmem_file_create("media-slot",PAGE_SIZE,FILE_READ|FILE_WRITE,
		&slot),"create a slot buffer");
	if(slot){
			static ipcbus_writer rw;
		const void*request;
		size_t request_len;
		ipcbus_writer_init(&rw,NULL,0);
		ipcbus_write_map_begin(&rw);
		ipcbus_write_key(&rw,"slots");
		ipcbus_write_array_begin(&rw);
		ipcbus_write_map_begin(&rw);
		ipcbus_write_key(&rw,"index");ipcbus_write_int(&rw,64);
		ipcbus_write_key(&rw,"role");ipcbus_write_string(&rw,"frame");
		ipcbus_write_key(&rw,"fd");ipcbus_write_fd(&rw,0);
		ipcbus_write_key(&rw,"size");ipcbus_write_int(&rw,PAGE_SIZE);
		ipcbus_write_map_end(&rw);
		ipcbus_write_array_end(&rw);
		ipcbus_write_map_end(&rw);
		r=ipcbus_writer_finish(&rw,&request,&request_len);
		if(!r)r=ipcbus_kconn_call_handles(NULL,session->path,
			"RegisterBuffers",request,request_len,&slot,1,reply,
			sizeof(reply),&len,&status,0,handles,1,&handle_count);
		ipcbus_writer_fini(&rw);
		check(!r&&!status&&handle_count==0,"RegisterBuffers accepts a frame slot");
		r=0;
		if(!r&&slot){
			aux_media_sqe decode={.opcode=AUX_MEDIA_OP_GIVE_FRAME,
				.nr_slots=1,.generation=1,.user_data=0x4000000,
				.slots={64}};
			r=submit_sqe(session,ring,mm,count_address,&decode);
			check(!r,"submit a frame job with a registered slot");
			for(unsigned i=0;i<1000&&!__atomic_load_n(&held_ready,
				__ATOMIC_ACQUIRE);i++)task_msleep(1);
			if(!__atomic_load_n(&held_ready,__ATOMIC_ACQUIRE))
				log_error("media: held job timeout queued=%u owned=%u "
					"state=%d held=%p gen=%llu slot=%u/%u/%u "
					"cq=%u/%u sq=%u/%u",
					session->queued,session->owned,session->state,
					held_job,(unsigned long long)session->generation,
					session->slots[64].registered,
					session->slots[64].pending,
					session->slots[64].role,
					(uint32_t)session->hdr->cq_tail,
					(uint32_t)session->hdr->cq_head,
					(uint32_t)session->hdr->sq_tail,
					(uint32_t)session->hdr->sq_head);
			media_job*job=NULL;
			mutex_lock_uninterruptible(&held_lock);
			job=held_job;
			held_job=NULL;
			held_ready=false;
			mutex_unlock(&held_lock);
			check(job!=NULL,"the test device holds the decode job");
			if(job){
				static ipcbus_writer uw;
				const void*request;
				size_t request_len;
				ipcbus_writer_init(&uw,NULL,0);
				ipcbus_write_map_begin(&uw);
				ipcbus_write_key(&uw,"indices");
				ipcbus_write_array_begin(&uw);
				ipcbus_write_int(&uw,64);
				ipcbus_write_array_end(&uw);
				ipcbus_write_map_end(&uw);
				int ur=ipcbus_writer_finish(&uw,&request,
					&request_len);
				int32_t ustatus=0;
				size_t ulen=0;
				if(!ur)ur=ipcbus_kconn_call(NULL,session->path,
					"UnregisterBuffers",request,request_len,
					reply,sizeof(reply),&ulen,&ustatus,0);
				ipcbus_writer_fini(&uw);
				view=ipcbus_view_root(reply,ulen,NULL);
				ipcbus_view pending=ipcbus_view_get(view,"pending");
				check(!ur&&!ustatus&&ipcbus_view_count(pending)==1,
					"unregistering an in-flight slot defers release");
				media_job_complete(job,0,0,job->sqe.pts,
					AUX_MEDIA_SLOT_NONE,0,0);
				aux_media_cqe retired={0},released={0};
				bool have_retired=pop_cqe(session,&retired);
				bool have_released=pop_cqe(session,&released);
				check(have_retired&&have_released&&
					!retired.result&&retired.user_data==0x4000000&&
					!released.result&&
					released.flags==AUX_CQE_SLOT_RELEASED,
					"a retired in-flight slot emits a release event");
			}
		}
		file_unref(slot);
	}
	check_account_limits(session,ring,mm,count_address);
	if(session){
		aux_media_sqe freed={.opcode=AUX_MEDIA_OP_GIVE_FRAME,.nr_slots=1,
			.generation=1,.user_data=0x4000100,.slots={64}};
		check(!submit_sqe(session,ring,mm,count_address,&freed)&&
			reap_cqe(session,-EINVAL,0,0x4000100),
			"an SQE for a released slot fails with EINVAL");
		aux_media_sqe stale={.opcode=AUX_MEDIA_OP_NOP,.generation=2,
			.user_data=0x4000200};
		check(!submit_sqe(session,ring,mm,count_address,&stale)&&
			reap_cqe(session,-ESTALE,0,0x4000200),
			"an SQE with an old generation fails with ESTALE");
		aux_media_sqe oversized={.opcode=AUX_MEDIA_OP_DECODE,
			.nr_slots=1,.generation=1,.param_offset=0,
			.param_size=AUX_MEDIA_PARAM_MAX+1,
			.user_data=0x4000300,.slots={AUX_MEDIA_SLOT_NONE}};
		check(!submit_sqe(session,ring,mm,count_address,&oversized)&&
			reap_cqe(session,-E2BIG,0,0x4000300),
			"an oversized parameter block fails with E2BIG");
		check_out_fence(session,ring,mm,count_address);
		check_drain_and_flush(session,ring,mm,count_address);
		media_session_close(session);
		session=NULL;
	}
	if(test_dev)check_global_session_limit(test_dev);
	if(test_dev)check_death_reclaim(test_dev);
	check_create_failures();
	if(test_dev)check_create_keeps_mm(test_dev);
	check_close_without_ring();
	check_unregister_waits();
out:
	if(session)media_session_close(session);
	if(ring)file_unref(ring);
	if(mm)mm_unref(mm);
	task_current()->files=old_files;
	old_files=NULL;
	if(files)fdtable_unref(files);
	if(test_dev){
		media_device_unregister(test_dev);
		test_dev=NULL;
		/* Room for the changes of the other test devices queued before this one. */
		struct ipcbus_recv_ent entries[8];
		uint32_t handles[8];
		size_t count=0,released=0;
		int wr=ipcbus_kconn_recv(watch_conn,NULL,0,entries,
			ARRAY_SIZE(entries),100,&count);
		bool removed=false;
		for(size_t i=0;!wr&&i<count;i++){
			if(entries[i].handle)handles[released++]=entries[i].handle;
			ipcbus_view value=ipcbus_kconn_value(watch_conn,&entries[i]);
			if(!array_contains_string(value,
				"/kernel/media/mediatest0"))removed=true;
		}
		check(!wr&&count>=1&&removed,
			"the media device watch reports removal");
		if(released)ipcbus_kconn_recv(watch_conn,handles,released,NULL,0,0,
			&released);
	}
	if(watch_sub)ipcbus_ksub_destroy(watch_sub);
	if(intruder)ipcbus_kconn_destroy(intruder);
	if(watch_conn)ipcbus_kconn_destroy(watch_conn);
	check(!property_get("/kernel/media","Devices",property_value,
		sizeof(property_value),&view)&&
		!array_contains_string(view,"/kernel/media/mediatest0"),
		"Devices omits the removed media device");
	log_info("media-core self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(media_core,"media-core",
	"media core, session ring and slot registration",selftest_run,
	SELFTEST_DEFAULT);
