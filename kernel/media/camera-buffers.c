/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/dma/sync-file.h>
#include"camera-internal.h"

typedef struct camera_fence_object{
	dma_fence base;
	spinlock lock;
}camera_fence_object;

static const char*fence_name(dma_fence*f){
	(void)f;
	return "camera-test";
}

static void free_fence(dma_fence*f){free(f);}

static const dma_fence_ops fence_ops={
	.get_driver_name=fence_name,.get_timeline_name=fence_name,.release=free_fence,
};

dma_fence*camera_fake_fence(uint64_t context,uint64_t seqno){
	camera_fence_object*f=zalloc(sizeof(*f));
	if(!f)return NULL;
	spinlock_init(&f->lock);
	dma_fence_init(&f->base,&fence_ops,&f->lock,context,seqno);
	return &f->base;
}

static int reply_integer(camera_session*s,ipcbus_kcall*call,const char*key,uint64_t val){
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	if(key)camera_int(&w,key,val);
	ipcbus_write_map_end(&w);
	int error=camera_reply(call,s->gen,&w,NULL);
	ipcbus_writer_fini(&w);
	return error;
}

static bool int_equals(ipcbus_view map,const char*key,uint32_t expected){
	int64_t actual;
	return !camera_get_int(map,key,&actual)&&actual==expected;
}

static int check_layout(ipcbus_view layout,const camera_stream*stream){
	uint32_t size=stream->width*stream->height;
	size_t len;
	const void*modifier=ipcbus_view_blob(ipcbus_view_get(layout,"modifier"),&len);
	if(ipcbus_view_type(layout)!=IPCBUS_TYPE_MAP||ipcbus_view_count(layout)!=6||
	   !modifier||len!=8)return EINVAL;
	uint64_t bits;
	memcpy(&bits,modifier,sizeof(bits));
	if(bits)return ENOTSUP;
	if(!int_equals(layout,"fourcc",CAMERA_FOURCC))return ENOTSUP;
	if(!int_equals(layout,"width",stream->width)||!int_equals(layout,"height",stream->height)||
	   !int_equals(layout,"size",size))return ERANGE;
	ipcbus_view planes=ipcbus_view_get(layout,"planes");
	if(ipcbus_view_type(planes)!=IPCBUS_TYPE_ARRAY||ipcbus_view_count(planes)!=1)return EINVAL;
	ipcbus_view plane=ipcbus_view_at(planes,0);
	if(ipcbus_view_type(plane)!=IPCBUS_TYPE_MAP||ipcbus_view_count(plane)!=3)return EINVAL;
	return int_equals(plane,"offset",0)&&int_equals(plane,"pitch",stream->width)&&
		int_equals(plane,"length",size)?0:ERANGE;
}

static void release_buffer(camera_slot*b){
	if(b->map)shmem_kunmap(b->map);
	if(b->buffer)file_unref(b->buffer);
	*b=(camera_slot){0};
}

void camera_release_slot(camera_session*s,unsigned index){
	release_buffer(&s->slots[index]);
	camera_notify(s,CAMERA_SLOT_RELEASED,0,0);
}

void camera_drop_bindings(camera_session*s){
	for(unsigned i=0;i<CAMERA_SLOTS;i++)release_buffer(&s->slots[i]);
}

static int check_generation(camera_session*s,ipcbus_view body,unsigned keys){
	int64_t gen;
	if(ipcbus_view_count(body)!=keys||camera_get_int(body,"gen",&gen))return EINVAL;
	return (uint64_t)gen==s->gen?0:ESTALE;
}

static bool same_buffer(file*a,file*b){
	return a&&b&&a->private==b->private;
}

static int acquire_buffer(camera_session*s,ipcbus_kcall*call,ipcbus_view item,
	unsigned*index,camera_slot*b){
	int64_t i,stream_id;
	if(ipcbus_view_type(item)!=IPCBUS_TYPE_MAP||ipcbus_view_count(item)!=4||
	   camera_get_int(item,"index",&i)||camera_get_int(item,"stream",&stream_id))return EINVAL;
	if(i<0||i>=CAMERA_SLOTS)return ERANGE;
	if(s->slots[i].buffer)return EBUSY;
	const camera_stream*stream=NULL;
	for(unsigned j=0;j<s->nstreams;j++)if(s->streams[j].id==stream_id)stream=&s->streams[j];
	if(!stream)return EINVAL;
	int error=check_layout(ipcbus_view_get(item,"layout"),stream);
	if(error)return error;
	ipcbus_view fd=ipcbus_view_get(item,"fd");
	if(ipcbus_view_type(fd)!=IPCBUS_TYPE_FD)return EINVAL;
	b->buffer=ipcbus_kcall_file(call,fd);
	if(!b->buffer)return EBADF;
	unsigned seals;
	if(shmem_get_seals(b->buffer,&seals))return EINVAL;
	const unsigned fixed=SHMEM_SEAL_SHRINK|SHMEM_SEAL_GROW;
	if((seals&fixed)!=fixed||!(b->buffer->flags&FILE_WRITE))return EACCES;
	for(unsigned j=0;j<CAMERA_SLOTS;j++)
		if(same_buffer(s->slots[j].buffer,b->buffer))return EBUSY;
	b->size=stream->width*stream->height;
	size_t size;
	error=file_get_size(b->buffer,&size);
	if(error)return error;
	if(size<b->size)return ERANGE;
	b->stream=stream_id;
	*index=i;
	return shmem_kmap(b->buffer,0,b->size,true,&b->map,(void**)&b->data);
}

int camera_register_buffers(camera_session*s,ipcbus_kcall*call,ipcbus_view body){
	int error=check_generation(s,body,2);
	if(error)return error;
	ipcbus_view items=ipcbus_view_get(body,"items");
	if(ipcbus_view_type(items)!=IPCBUS_TYPE_ARRAY)return EINVAL;
	unsigned count=ipcbus_view_count(items);
	if(!count||count>16)return count?E2BIG:EINVAL;
	if(count!=ipcbus_kcall_nfiles(call))return EINVAL;
	if(s->next_cookie>INT64_MAX-count)return EOVERFLOW;
	camera_slot staged[16]={0};
	unsigned indexes[16];
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"bindings");ipcbus_write_array_begin(&w);
	for(unsigned i=0;i<count;i++){
		error=acquire_buffer(s,call,ipcbus_view_at(items,i),&indexes[i],&staged[i]);
		if(error)goto out;
		for(unsigned j=0;j<i;j++)if(indexes[j]==indexes[i]||
		   same_buffer(staged[j].buffer,staged[i].buffer)){error=EBUSY;goto out;}
		staged[i].cookie=s->next_cookie+i+1;
		ipcbus_write_map_begin(&w);
		camera_int(&w,"index",indexes[i]);
		camera_int(&w,"cookie",staged[i].cookie);
		ipcbus_write_map_end(&w);
	}
	ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	error=camera_reply(call,s->gen,&w,NULL);
	if(!error){
		for(unsigned i=0;i<count;i++){
			s->slots[indexes[i]]=staged[i];
			staged[i]=(camera_slot){0};
		}
		s->next_cookie+=count;
		camera_notify(s,0,0,0);
		ipcbus_kcall_reply_commit(call);
	}
out:
	for(unsigned i=count;i;i--)release_buffer(&staged[i-1]);
	ipcbus_writer_fini(&w);
	return error;
}

int camera_unregister_buffers(camera_session*s,ipcbus_kcall*call,ipcbus_view body){
	int error=check_generation(s,body,2);
	if(error)return error;
	ipcbus_view bindings=ipcbus_view_get(body,"bindings");
	if(ipcbus_view_type(bindings)!=IPCBUS_TYPE_ARRAY)return EINVAL;
	size_t count=ipcbus_view_count(bindings);
	if(!count||count>CAMERA_SLOTS)return count?E2BIG:EINVAL;
	uint64_t mask=0;
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"pending");ipcbus_write_array_begin(&w);
	for(unsigned i=0;i<count;i++){
		ipcbus_view binding=ipcbus_view_at(bindings,i);
		int64_t slot,cookie;
		if(ipcbus_view_type(binding)!=IPCBUS_TYPE_MAP||ipcbus_view_count(binding)!=2||
		   camera_get_int(binding,"index",&slot)||camera_get_int(binding,"cookie",&cookie)||
		   slot<0||slot>=CAMERA_SLOTS||(mask&(1ULL<<slot))){error=EINVAL;goto out;}
		camera_slot*b=&s->slots[slot];
		if(!b->buffer||b->retiring||b->cookie!=(uint64_t)cookie){error=ESTALE;goto out;}
		mask|=1ULL<<slot;
		if(b->busy)ipcbus_write_int(&w,slot);
	}
	ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	error=camera_reply(call,s->gen,&w,NULL);
	if(!error){
		for(unsigned i=0;i<CAMERA_SLOTS;i++)if(mask&(1ULL<<i)){
			if(s->slots[i].busy)s->slots[i].retiring=true;
			else release_buffer(&s->slots[i]);
		}
		camera_notify(s,0,0,0);
		ipcbus_kcall_reply_commit(call);
	}
out:
	ipcbus_writer_fini(&w);
	return error;
}

void camera_purge_tokens(camera_session*s){
	for(unsigned i=0;i<CAMERA_SQ_ENTRIES;i++)if(s->fences[i].file){
		file_unref(s->fences[i].file);
		s->fences[i]=(camera_fence){0};
	}
}

int camera_bind_acquire(camera_session*s,ipcbus_kcall*call,ipcbus_view body){
	int error=check_generation(s,body,2);
	if(error)return error;
	ipcbus_view value=ipcbus_view_get(body,"fence");
	if(ipcbus_kcall_nfiles(call)!=1||ipcbus_view_type(value)!=IPCBUS_TYPE_FD)return EINVAL;
	unsigned index=0;
	while(index<CAMERA_SQ_ENTRIES&&s->fences[index].file)index++;
	if(index==CAMERA_SQ_ENTRIES)return EBUSY;
	if(s->next_token==INT64_MAX)return EOVERFLOW;
	file*fence=ipcbus_kcall_file(call,value);
	if(!fence)return EBADF;
	error=sync_file_is_file(fence)?reply_integer(s,call,"token",s->next_token+1):EINVAL;
	if(!error){
		s->fences[index]=(camera_fence){.file=fence,.token=++s->next_token};
		ipcbus_kcall_reply_commit(call);
	}else file_unref(fence);
	return error;
}

int camera_unbind_acquire(camera_session*s,ipcbus_kcall*call,ipcbus_view body){
	int error=check_generation(s,body,2);
	if(error)return error;
	int64_t token;
	if(camera_get_int(body,"token",&token))return EINVAL;
	for(unsigned i=0;i<CAMERA_SQ_ENTRIES;i++)
		if(s->fences[i].file&&s->fences[i].token==(uint64_t)token){
			error=reply_integer(s,call,NULL,0);
			if(!error){
				file_unref(s->fences[i].file);
				s->fences[i]=(camera_fence){0};
				ipcbus_kcall_reply_commit(call);
			}
			return error;
		}
	return ESTALE;
}

int camera_export_fence(camera_session*s,ipcbus_kcall*call,ipcbus_view body){
	int error=check_generation(s,body,3);
	if(error)return error;
	int64_t id,stream;
	if(camera_get_int(body,"request_id",&id)||camera_get_int(body,"stream",&stream)||id<=0||
	   stream<0||stream>=CAMERA_NO_SLOT)return EINVAL;
	error=camera_ring_ack(s);
	if(error){camera_session_stop(s,error,CAMERA_FAULT);return error;}
	camera_job*job=NULL;
	for(unsigned i=0;i<CAMERA_INFLIGHT;i++)if(s->jobs[i].id==(uint64_t)id)job=&s->jobs[i];
	for(unsigned i=0;i<CAMERA_CQ_ENTRIES;i++)if(s->completed[i].id==(uint64_t)id)job=&s->completed[i];
	if(!job)return (uint64_t)id>s->last_request?EAGAIN:ENOENT;
	for(unsigned i=0;i<job->count;i++)if(job->streams[i]==stream){
		file*fd=sync_file_create(job->release[i]);
		if(!fd)return ENOMEM;
		ipcbus_writer w;
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"fence");ipcbus_write_fd(&w,0);
		ipcbus_write_map_end(&w);
		error=camera_reply(call,s->gen,&w,fd);
		if(!error)ipcbus_kcall_reply_commit(call);
		ipcbus_writer_fini(&w);
		file_unref(fd);
		return error;
	}
	return ENOENT;
}
