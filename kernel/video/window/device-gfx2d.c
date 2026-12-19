/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/cmdline.h>
#include<kernel/time/timer.h>
#include<kernel/interaction/display/gfx2d.h>
#include"device-private.h"

_Static_assert(offsetof(struct gfx2d_cmd,paint)==GFX2D_V1_SIZE,"gfx2d v1 layout");
_Static_assert(sizeof(struct gfx2d_cmd)==GFX2D_V2_SIZE,"gfx2d v2 layout");

typedef struct window_gfx_bo window_gfx_bo;
#define WINDOW_GFX_BUCKETS 256U
struct window_gfx_bo{
	window_gfx_bo*next;
	window_gfx_bo*hash_next;
	gfx_bo*bo;
	uint32_t id;
};

struct window_gfx2d{
	window_gfx_bo*bos;
	window_gfx_bo*buckets[WINDOW_GFX_BUCKETS];
	uint32_t next_id,count;
	size_t bytes;
};

#ifdef CONFIG_FULL_SELFTEST
static window_gfx2d_queue_ref_test_hook window_gfx2d_queue_ref_hook;
static void*window_gfx2d_queue_ref_hook_data;
static window_gfx2d_queue_ref_test_hook window_gfx2d_queue_fence_hook;
static void*window_gfx2d_queue_fence_hook_data;

void window_gfx2d_set_queue_ref_test_hook(
	window_gfx2d_queue_ref_test_hook hook,void*data
){
	window_gfx2d_queue_ref_hook=hook;
	window_gfx2d_queue_ref_hook_data=data;
}

void window_gfx2d_set_queue_fence_test_hook(
	window_gfx2d_queue_ref_test_hook hook,void*data
){
	window_gfx2d_queue_fence_hook=hook;
	window_gfx2d_queue_fence_hook_data=data;
}

void window_gfx2d_queue_fence_test_hook(
	window_client*client,gfx2d_queue*queue
){
	if(window_gfx2d_queue_fence_hook)
		window_gfx2d_queue_fence_hook(client,queue,window_gfx2d_queue_fence_hook_data);
}
#endif

static gfx_bo*window_gfx_bo_find(window_client*client,uint32_t id){
	if(id&&client->gfx)for(window_gfx_bo*b=client->gfx->buckets[id&(WINDOW_GFX_BUCKETS-1U)];b;b=b->hash_next)
		if(b->id==id)return b->bo;
	return NULL;
}

gfx2d_queue*window_gfx2d_queue_ref(window_client*client){
	gfx2d_queue*queue=NULL;
	uintn_t flags;
	if(!client||client->closing||client->closed)return NULL;
	flags=spinlock_lock_irqsave(&client->device->clients_lock);
	if(!client->closing&&!client->closed&&client->gfx_queue)
		queue=gfx2d_queue_get(client->gfx_queue);
	spinlock_unlock_irqrestore(&client->device->clients_lock,flags);
#ifdef CONFIG_FULL_SELFTEST
	if(queue&&window_gfx2d_queue_ref_hook)
		window_gfx2d_queue_ref_hook(client,queue,window_gfx2d_queue_ref_hook_data);
#endif
	return queue;
}

int window_gfx2d_bo_ref(window_client*client,uint32_t id,gfx_bo**result){
	if(client->closing||client->closed)return ENODEV;
	gfx_bo*bo=window_gfx_bo_find(client,id);
	if(!bo)return ENOENT;
	gfx_bo_get(bo);
	*result=bo;
	return 0;
}

static int window_gfx_bo_add(window_request*request,bool import){
	window_client*client=request->client;
	struct window_gfx2d*g;
	window_gfx_bo*b;
	ipcbus_kshm shm;
	uint32_t w,h,stride,fmt;
	int r;
	CHKRET(window_arg_require(window_arg_u32(request,"width",&w)));
	CHKRET(window_arg_require(window_arg_u32(request,"height",&h)));
	CHKRET(window_arg_require(window_arg_u32(request,"stride",&stride)));
	CHKRET(window_arg_require(window_arg_u32(request,"format",&fmt)));
	if(!client->gfx&&!(client->gfx=zalloc(sizeof(*client->gfx))))return ENOMEM;
	g=client->gfx;
	if(g->count==GFX2D_MAX_BOS)return ENOSPC;
	if(g->next_id==UINT32_MAX)return EOVERFLOW;
	if(!stride&&fmt>=FORMAT_RGB565&&fmt<=FORMAT_A8){
		unsigned bytes=fmt==FORMAT_A8?1:color_format_bytes(fmt);
		if(w>GFX2D_MAX_SIZE/bytes)return EOVERFLOW;
		stride=w*bytes;
	}
	if(!h||stride>(GFX2D_MAX_CLIENT_BYTES-g->bytes)/h)return EOVERFLOW;
	if(!(b=zalloc(sizeof(*b))))return ENOMEM;
	if(import){
		r=ipcbus_kcall_shm(request->call,ipcbus_view_get(request->args,"shm"),&shm);
		if(!r){
			r=gfx_bo_import(&shm,w,h,stride,(color_format)fmt,&b->bo);
			file_unref(shm.file);
		}
	}else r=gfx_bo_create(w,h,stride,(color_format)fmt,&b->bo);
	if(r){free(b);return r;}
	b->id=++g->next_id;
	b->next=g->bos,g->bos=b,g->count++,g->bytes+=b->bo->size;
	unsigned bucket=b->id&(WINDOW_GFX_BUCKETS-1U);
	b->hash_next=g->buckets[bucket],g->buckets[bucket]=b;
	window_reply_uint(request,"bo",b->id);
	window_reply_uint(request,"stride",b->bo->stride);
	if(!import)return window_reply_shm(request,"shm",b->bo->memfd,b->bo->size,true);
	return 0;
}

int window_method_bo_create(window_request*request){
	return window_gfx_bo_add(request,false);
}

int window_method_bo_import(window_request*request){
	return window_gfx_bo_add(request,true);
}

int window_method_bo_release(window_request*request){
	struct window_gfx2d*g=request->client->gfx;
	uint32_t id;
	CHKRET(window_arg_require(window_arg_u32(request,"bo",&id)));
	if(g)for(window_gfx_bo**p=&g->bos;*p;p=&(*p)->next){
		window_gfx_bo*b=*p;
		if(b->id!=id)continue;
		*p=b->next,g->count--,g->bytes-=b->bo->size;
		window_gfx_bo**link=&g->buckets[id&(WINDOW_GFX_BUCKETS-1U)];
		while(*link&&*link!=b)link=&(*link)->hash_next;
		if(*link)*link=b->hash_next;
		gfx_bo_put(b->bo);
		free(b);
		return 0;
	}
	return ENOENT;
}

static int window_gfx2d_commands(window_request*request,bool check_only){
	window_client*client=request->client,*owner=NULL;
	gfx2d_queue*acquire=NULL,*queue=NULL;
	gfx2d_op*ops;
	const void*blob;
	shmem_kmapping*mapping=NULL;
	size_t length,count,packet;
	uint32_t id=0,version=1;
	uint64_t release;
	uint64_t start=cmdline_lookup("gfx2d_ipc_profile")>=0?timer_read_tick():0,copied=0,resolved=0;
	int64_t seq=0;
	bool preflight = false;
	int r;
	if(client->activity&&!window_activity_draws(client->activity))return EAGAIN;
	r=window_arg_u32(request,"version",&version);
	if(r&&r!=ENOENT)return r;
	if(version!=1&&version!=GFX2D_ABI_VERSION)return ENOTSUP;
	packet=version==1?GFX2D_V1_SIZE:sizeof(struct gfx2d_cmd);
	if (!check_only) {
		r = window_arg_bool(request, "check", &preflight);
		if (r && r != ENOENT)
			return r;
	}
	r=window_arg_u32(request,"acquire_client",&id);
	if(r&&r!=ENOENT)return r;
	r=window_arg_int(request,"acquire",&seq);
	if(r&&r!=ENOENT)return r;
	if(!id&&seq)return EINVAL;
	if(id){
		owner=window_client_find(request->device,id,client->bus);
		if(!owner)return ENOENT;
		if(!window_client_called_by(owner,request->call)){window_client_put(owner);return EPERM;}
		acquire=window_gfx2d_queue_ref(owner);
		if(!acquire){window_client_put(owner);return EINVAL;}
	}
	r=window_arg_blob(request,"ops",&blob,&length);
	if(!r&&ipcbus_view_get(request->args,"ops_shm").at){r=EINVAL;goto out;}
	if(r==ENOENT){
		ipcbus_kshm shared;
		void*data;
		r=ipcbus_kcall_shm(request->call,ipcbus_view_get(request->args,"ops_shm"),&shared);
		if(!r){
			length=shared.size;
			if(!shared.size||shared.size>GFX2D_MAX_OPS*packet)r=EINVAL;
			else r=shmem_kmap(shared.file,shared.offset,length,false,&mapping,&data);
			file_unref(shared.file);
		}
		if(!r)blob=data;
	}
	if(r){r=window_arg_require(r);goto out;}
	if(!length||length%packet||length/packet>GFX2D_MAX_OPS){r=EINVAL;goto out;}
	count=length/packet;
	if(!(ops=calloc(count,sizeof(*ops)))){r=ENOMEM;goto out;}
	for(size_t i=0;i<count;i++)memcpy(&ops[i].cmd,(const uint8_t*)blob+i*packet,packet);
	window_arg_shm_release(mapping);
	mapping=NULL;
	if(start)copied=timer_read_tick();
	uint32_t last_dst_id=0,last_src_id=0;
	gfx_bo*last_dst=NULL,*last_src=NULL;
	for(size_t i=0;i<count;i++){
		if(version==1&&ops[i].cmd.op>GFX2D_CONVERT){r=ENOTSUP;goto free_ops;}
		if(ops[i].cmd.dst&&ops[i].cmd.dst==last_dst_id)ops[i].dst=last_dst;
		else{
			ops[i].dst=window_gfx_bo_find(client,ops[i].cmd.dst);
			if(ops[i].dst)last_dst_id=ops[i].cmd.dst,last_dst=ops[i].dst;
		}
		if(!ops[i].cmd.src)ops[i].src=NULL;
		else if(ops[i].cmd.src==last_src_id)ops[i].src=last_src;
		else{
			ops[i].src=window_gfx_bo_find(client,ops[i].cmd.src);
			if(ops[i].src)last_src_id=ops[i].cmd.src,last_src=ops[i].src;
		}
		if(!ops[i].dst||(gfx2d_uses_source(ops[i].cmd.op)?!ops[i].src:ops[i].cmd.src)){
			r=ENOENT;goto free_ops;
		}
	}
	if(start)resolved=timer_read_tick();
	if (check_only || preflight) {
		r = gfx2d_check_batch(ops, count);
		if (check_only || r)
			goto free_ops;
	}
	queue=window_gfx2d_queue_ref(client);
	if(!queue){
		if(!(queue=gfx2d_queue_create())){r=ENOMEM;goto free_ops;}
		/* The owner reference is published while control_lock is held. */
		uintn_t flags=spinlock_lock_irqsave(&client->device->clients_lock);
		if(client->closing||client->closed){
			spinlock_unlock_irqrestore(&client->device->clients_lock,flags);
			gfx2d_queue_destroy(queue);
			queue=NULL;
			r=ENODEV;
			goto free_ops;
		}
		client->gfx_queue=queue;
		gfx2d_queue_get(queue);
		spinlock_unlock_irqrestore(&client->device->clients_lock,flags);
	}
	r=gfx2d_submit(queue,ops,count,acquire,(uint64_t)seq,&release);
	if(start)log_info("gfx2d IPC ops=%zu copy_us=%"FMT_U64" lookup_us=%"FMT_U64" queue_us=%"FMT_U64,
		count,(copied-start)*1000000U/timer_read_freq(),(resolved-copied)*1000000U/timer_read_freq(),
		(timer_read_tick()-resolved)*1000000U/timer_read_freq());
	/* IPC integers carry all 64 sequence bits, including the sign bit. */
	if(!r)window_reply_int(request,"seq",(int64_t)release);
free_ops:
	free(ops);
out:
	window_arg_shm_release(mapping);
	if(queue)gfx2d_queue_put(queue);
	if(acquire)gfx2d_queue_put(acquire);
	if(owner)window_client_put(owner);
	return r;
}

int window_method_gfx2d_submit(window_request*request){return window_gfx2d_commands(request,false);}
int window_method_gfx2d_check(window_request*request){return window_gfx2d_commands(request,true);}
int window_method_gfx2d_info(window_request*request){
	bool profile=false;
	int r=window_arg_bool(request,"profile",&profile);
	if(r&&r!=ENOENT)return r;
	window_reply_uint(request,"version",GFX2D_ABI_VERSION);
	ipcbus_write_key(&request->reply,"engines");
	gfx2d_engines_write(&request->reply);
	if(profile){
		ipcbus_write_key(&request->reply,"profiles");
		gfx2d_profiles_write(&request->reply);
	}
	return 0;
}

int window_method_gfx2d_wait(window_request*request){
	int64_t seq,timeout;
	uint64_t hardware,software;
	int r;
	gfx2d_queue*q;
	CHKRET(window_arg_require(window_arg_int(request,"seq",&seq)));
	CHKRET(window_arg_require(window_arg_int(request,"timeout",&timeout)));
	if(timeout< -1||timeout>INT32_MAX)return EINVAL;
	q=window_gfx2d_queue_ref(request->client);
	if(!q)return EINVAL;
	r=gfx2d_wait(q,(uint64_t)seq,(int)timeout);
	if(!r){
		gfx2d_queue_stats(q,&hardware,&software);
		window_reply_uint(request,"hardware",hardware);
		window_reply_uint(request,"software",software);
	}
	gfx2d_queue_put(q);
	return r;
}

void window_gfx2d_close(window_client*client){
	gfx2d_queue*queue;
	uintn_t flags=spinlock_lock_irqsave(&client->device->clients_lock);
	queue=client->gfx_queue;
	client->gfx_queue=NULL;
	spinlock_unlock_irqrestore(&client->device->clients_lock,flags);
	gfx2d_queue_destroy(queue);
	if(!client->gfx)return;
	while(client->gfx->bos){
		window_gfx_bo*b=client->gfx->bos;
		client->gfx->bos=b->next;
		gfx_bo_put(b->bo);
		free(b);
	}
	free(client->gfx);
	client->gfx=NULL;
}

void window_gfx2d_cancel(window_client*client){
	gfx2d_queue*queue;
	if(!client)return;
	queue=__atomic_load_n(&client->gfx_queue,__ATOMIC_ACQUIRE);
	gfx2d_queue_cancel(queue);
}

static void window_gfx2d_update(work_struct*work){
	window_device*dev;
	ipcbus_writer writer;
	const void*data;
	size_t length,cursor=0;
	(void)work;
	ipcbus_writer_init(&writer,NULL,0);
	gfx2d_engines_write(&writer);
	if(!ipcbus_writer_finish(&writer,&data,&length))
		while((dev=window_device_acquire_next_output(&cursor))){
			(void)mutex_lock_uninterruptible(&dev->lock);
			if(dev->engines)(void)ipcbus_kproperty_set(dev->engines,data,length);
			mutex_unlock(&dev->lock);
			window_device_release_output(dev);
		}
	ipcbus_writer_fini(&writer);
}

static DECLARE_WORK(window_gfx2d_work,window_gfx2d_update);

void gfx2d_engines_changed(void){
	(void)schedule_work(&window_gfx2d_work);
	color_convertor_schedule_benchmark();
}

int window_gfx2d_register(window_device*dev){
	ipcbus_writer writer;
	ipcbus_kproperty*prop=NULL;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&writer,NULL,0);
	gfx2d_engines_write(&writer);
	r=ipcbus_writer_finish(&writer,&data,&length);
	if(!r)r=ipcbus_kproperty_create(dev->path,"Engines",IPCBUS_PROP_READONLY,
		data,length,NULL,NULL,&prop);
	ipcbus_writer_fini(&writer);
	if(r)return r;
	(void)ipcbus_kproperty_set_perm(prop,0,0,0660,NULL,0);
	(void)mutex_lock_uninterruptible(&dev->lock);
	dev->engines=prop;
	mutex_unlock(&dev->lock);
	gfx2d_engines_changed();
	return 0;
}

void window_gfx2d_unregister(window_device*dev){
	ipcbus_kproperty*prop;
	(void)mutex_lock_uninterruptible(&dev->lock);
	prop=dev->engines,dev->engines=NULL;
	mutex_unlock(&dev->lock);
	if(prop)ipcbus_kproperty_destroy(prop);
}
