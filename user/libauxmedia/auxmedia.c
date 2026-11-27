/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<defines.h>
#include<stdbool.h>
#include<poll.h>
#include<stdio.h>
#include<stdlib.h>
#include<sys/stat.h>
#include<string.h>
#include<unistd.h>
#include<sys/mman.h>
#include<auxmedia.h>
#include<ipcbus.h>

static int call(aux_media_session*session,const char*name,ipcbus_writer*w,
	ipcbus_result*result){
	memset(result,0,sizeof(*result));
	int r=ipcbus_call_method_writer(session->bus,session->path,name,w,
		result);
	ipcbus_writer_fini(w);
	if(r<0)return -1;
	if(result->status<0){errno=-result->status;return -1;}
	return 0;
}

static bool power_of_two(uint32_t value){
	return value>=2U&&!(value&(value-1U));
}

int aux_media_ring_fd_validate(int fd,size_t ring_size){
	struct stat st;
	if(fd<0||ring_size>AUX_MEDIA_RING_MAX_SIZE||fstat(fd,&st)<0||
		st.st_size<0||(uint64_t)st.st_size<ring_size)return EPROTO;
	return 0;
}

int aux_media_ring_validate(const aux_media_ring_hdr*hdr,size_t ring_size){
	uint64_t limit=ring_size,sq_end,cq_end,param_end,meta_end;
	if(!hdr||ring_size<PAGE_SIZE||ring_size&(PAGE_SIZE-1U))return EPROTO;
	if(hdr->magic!=AUX_MEDIA_RING_MAGIC||
		hdr->abi_version!=AUX_MEDIA_ABI_VERSION||
		hdr->hdr_size!=AUX_MEDIA_HDR_SIZE||
		hdr->sqe_size!=AUX_MEDIA_SQE_SIZE||
		hdr->cqe_size!=AUX_MEDIA_CQE_SIZE||
		!power_of_two(hdr->sq_entries)||!power_of_two(hdr->cq_entries))
		return EPROTO;
	if((uint64_t)hdr->sq_entries*hdr->sqe_size>
		limit-PAGE_SIZE)return EPROTO;
	sq_end=PAGE_SIZE+(uint64_t)hdr->sq_entries*hdr->sqe_size;
	if((uint64_t)hdr->cq_entries*hdr->cqe_size>limit-sq_end)
		return EPROTO;
	cq_end=sq_end+(uint64_t)hdr->cq_entries*hdr->cqe_size;
	if(!hdr->param_size||!hdr->meta_size||
		hdr->param_offset&(PAGE_SIZE-1U)||
		hdr->meta_offset&(PAGE_SIZE-1U)||hdr->param_offset<cq_end||
		hdr->param_offset>limit||hdr->param_size>limit-hdr->param_offset)
		return EPROTO;
	param_end=hdr->param_offset+hdr->param_size;
	if(hdr->meta_offset<param_end||hdr->meta_offset>limit||
		hdr->meta_size>limit-hdr->meta_offset)return EPROTO;
	meta_end=hdr->meta_offset+hdr->meta_size;
	if(meta_end>limit)return EPROTO;
	return 0;
}

int aux_media_open(aux_media_session*session,const char*device,
	const char*codec,const char*direction,uint32_t width,uint32_t height){
	if(!session||!device||!codec||!direction)return errno=EINVAL,-1;
	memset(session,0,sizeof(*session));
	session->ring_fd=-1;
	session->bus=ipcbus_create();
	if(session->bus<0)return -1;
	ipcbus_writer writer;
	ipcbus_result result;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"codec");ipcbus_write_string(&writer,codec);
	ipcbus_write_key(&writer,"direction");
	ipcbus_write_string(&writer,direction);
	ipcbus_write_key(&writer,"width");ipcbus_write_int(&writer,width);
	ipcbus_write_key(&writer,"height");ipcbus_write_int(&writer,height);
	ipcbus_write_map_end(&writer);
	memset(&result,0,sizeof(result));
	if(ipcbus_call_method_writer(session->bus,device,"CreateSession",
	   &writer,&result)<0||result.status<0){
		if(result.status<0)errno=-result.status;
		ipcbus_result_release(session->bus,&result);
		ipcbus_writer_fini(&writer);
		ipcbus_destroy(session->bus);
		session->bus=-1;
		return -1;
	}
	const char*path=ipcbus_view_string(ipcbus_view_get(result.value,"path"),
		NULL);
	int64_t size=0;
	if(!path||strlen(path)>=sizeof(session->path)||
	   !ipcbus_view_int(ipcbus_view_get(result.value,"ring_size"),&size)||
	   size<=0){
		ipcbus_result_release(session->bus,&result);
		ipcbus_writer_fini(&writer);
		ipcbus_destroy(session->bus);
		session->bus=-1;
		return errno=EPROTO,-1;
	}
	strcpy(session->path,path);
	session->ring_size=(size_t)size;
	session->ring_fd=ipcbus_view_take_fd(ipcbus_view_get(result.value,
		"ring"));
	ipcbus_result_release(session->bus,&result);
	ipcbus_writer_fini(&writer);
	if(session->ring_fd<0){
		ipcbus_destroy(session->bus);
		session->bus=-1;
		return errno=EPROTO,-1;
	}
	if(aux_media_ring_fd_validate(session->ring_fd,session->ring_size)){
		aux_media_close(session);
		return errno=EPROTO,-1;
	}
	session->ring=mmap(NULL,session->ring_size,PROT_READ|PROT_WRITE,
		MAP_SHARED,session->ring_fd,0);
	if(session->ring==MAP_FAILED){
		int saved=errno;
		aux_media_close(session);
		return errno=saved,-1;
	}
	session->hdr=session->ring;
	session->generation=1;
	if(aux_media_ring_validate(session->hdr,session->ring_size)){
		aux_media_close(session);
		return errno=EPROTO,-1;
	}
	return 0;
}

int aux_media_configure(aux_media_session*session,uint32_t generation){
	ipcbus_writer writer;
	ipcbus_result result;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"generation");
	ipcbus_write_int(&writer,generation);
	ipcbus_write_map_end(&writer);
	int r=call(session,"Configure",&writer,&result);
	ipcbus_result_release(session->bus,&result);
	if(!r)session->generation=generation;
	return r;
}

int aux_media_register(aux_media_session*session,uint16_t index,
	const char*role,int fd,uint64_t size){
	ipcbus_writer writer;
	ipcbus_result result;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"slots");
	ipcbus_write_array_begin(&writer);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"index");ipcbus_write_int(&writer,index);
	ipcbus_write_key(&writer,"role");ipcbus_write_string(&writer,role);
	ipcbus_write_key(&writer,"fd");ipcbus_write_fd(&writer,fd);
	ipcbus_write_key(&writer,"size");ipcbus_write_int(&writer,(int64_t)size);
	ipcbus_write_map_end(&writer);
	ipcbus_write_array_end(&writer);
	ipcbus_write_map_end(&writer);
	int r=call(session,"RegisterBuffers",&writer,&result);
	ipcbus_result_release(session->bus,&result);
	return r;
}

int aux_media_unregister(aux_media_session*session,uint16_t index){
	ipcbus_writer writer;
	ipcbus_result result;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"indices");
	ipcbus_write_array_begin(&writer);
	ipcbus_write_int(&writer,index);
	ipcbus_write_array_end(&writer);
	ipcbus_write_map_end(&writer);
	int r=call(session,"UnregisterBuffers",&writer,&result);
	bool pending=false;
	if(!r){
		ipcbus_view values=ipcbus_view_get(result.value,"pending");
		for(size_t i=0;i<ipcbus_view_count(values);i++){
			int64_t value;
			if(ipcbus_view_int(ipcbus_view_at(values,(uint32_t)i),&value)&&
				value==index){pending=true;break;}
		}
	}
	ipcbus_result_release(session->bus,&result);
	if(pending)return errno=EINPROGRESS,-1;
	return r;
}

int aux_media_submit(aux_media_session*session,const aux_media_sqe*sqe){
	if(!session||!sqe)return errno=EINVAL,-1;
	if(aux_media_ring_validate(session->hdr,session->ring_size))
		return errno=EPROTO,-1;
	uint32_t tail=__atomic_load_n(&session->hdr->sq_tail,__ATOMIC_ACQUIRE);
	uint32_t head=__atomic_load_n(&session->hdr->sq_head,__ATOMIC_ACQUIRE);
	if(session->hdr->sq_entries<2||
		(uint32_t)(tail-head)>=session->hdr->sq_entries-1)
		return errno=EBUSY,-1;
	memcpy((uint8_t*)session->ring+PAGE_SIZE+
		(uint64_t)(tail&(session->hdr->sq_entries-1))*AUX_MEDIA_SQE_SIZE,
		sqe,sizeof(*sqe));
	__atomic_store_n(&session->hdr->sq_tail,tail+1,__ATOMIC_RELEASE);
	uint32_t count=1;
	ssize_t written=write(session->ring_fd,&count,sizeof(count));
	if(written!=sizeof(count)){
		int saved=errno?:EIO;
		uint32_t expected=tail+1;
		(void)__atomic_compare_exchange_n(&session->hdr->sq_tail,&expected,
			tail,false,__ATOMIC_RELEASE,__ATOMIC_RELAXED);
		return errno=saved,-1;
	}
	return 0;
}

bool aux_media_completion_pending(const aux_media_session*session,
	uint64_t user_data,uint32_t flags){
	if(!session||!session->hdr||!session->ring||
		aux_media_ring_validate(session->hdr,session->ring_size))return false;
	uint32_t head=__atomic_load_n(&session->hdr->cq_head,__ATOMIC_ACQUIRE);
	uint32_t tail=__atomic_load_n(&session->hdr->cq_tail,__ATOMIC_ACQUIRE);
	for(uint32_t at=head;at!=tail;at++){
		const aux_media_cqe*cqe=(const aux_media_cqe*)((const uint8_t*)
			session->ring+PAGE_SIZE+(uint64_t)session->hdr->sq_entries*
			AUX_MEDIA_SQE_SIZE+(uint64_t)(at&(session->hdr->cq_entries-1))*
			AUX_MEDIA_CQE_SIZE);
		if(cqe->user_data==user_data&&(!flags||
			(cqe->flags&flags)||cqe->result))return true;
	}
	return false;
}

int aux_media_wait(aux_media_session*session,aux_media_cqe*cqe,int timeout_ms){
	if(!session||!cqe)return errno=EINVAL,-1;
	if(aux_media_ring_validate(session->hdr,session->ring_size))
		return errno=EPROTO,-1;
	for(;;){
		uint32_t head=__atomic_load_n(&session->hdr->cq_head,__ATOMIC_ACQUIRE);
		uint32_t tail=__atomic_load_n(&session->hdr->cq_tail,__ATOMIC_ACQUIRE);
		if(head!=tail){
			memcpy(cqe,(uint8_t*)session->ring+PAGE_SIZE+
				(uint64_t)session->hdr->sq_entries*AUX_MEDIA_SQE_SIZE+
				(uint64_t)(head&(session->hdr->cq_entries-1))*
				AUX_MEDIA_CQE_SIZE,sizeof(*cqe));
			__atomic_store_n(&session->hdr->cq_head,head+1,__ATOMIC_RELEASE);
			return 0;
		}
		struct pollfd pfd={.fd=session->ring_fd,.events=POLLIN};
		int r=poll(&pfd,1,timeout_ms);
		if(r<0&&errno==EINTR)continue;
		if(r<0)return -1;
		if(!r)return errno=ETIMEDOUT,-1;
		if(pfd.revents&(POLLERR|POLLHUP|POLLNVAL))
			return errno=EPIPE,-1;
	}
}

void aux_media_close(aux_media_session*session){
	if(!session)return;
	if(session->ring&&session->ring!=MAP_FAILED&&session->ring_size)
		munmap(session->ring,session->ring_size);
	if(session->ring_fd>=0)close(session->ring_fd);
	if(session->bus>=0)ipcbus_destroy(session->bus);
	memset(session,0,sizeof(*session));
	session->bus=session->ring_fd=-1;
}
