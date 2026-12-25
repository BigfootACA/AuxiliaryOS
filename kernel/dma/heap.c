/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<fcntl.h>
#include<kernel/dma/buffer.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/mm/page.h>

typedef struct heap{
	const char*path;
	bool contiguous;
	mutex lock;
	size_t used,quota;
	ipcbus_kproperty*info;
	ipcbus_kmethod*allocate;
}heap;

#define DMA_HEAP_QUOTA (64U*1024U*1024U)

static heap heaps[]={
	{.path="/kernel/memory/heaps/system",.quota=DMA_HEAP_QUOTA,.lock=mutex_initiator("dma-heap")},
	{.path="/kernel/memory/heaps/contiguous",.contiguous=true,.quota=DMA_HEAP_QUOTA,.lock=mutex_initiator("dma-heap")},
};
/* Publication: heap_prepare() runs on every lookup under the path, from any number of callers. */
static mutex prepare_lock=mutex_initiator("dma-heap-prepare");

#ifdef CONFIG_SELFTEST
/* Selftests: runs in a prepare that found heap i unpublished, before it creates it. */
void(*dma_heap_test_create_hook)(unsigned i);
#endif

static void heap_release(void*context,size_t bytes){
	heap*h=context;
	mutex_lock_uninterruptible(&h->lock);
	h->used-=bytes;
	mutex_unlock(&h->lock);
}

static int heap_reserve(heap*h,size_t bytes){
	mutex_lock_uninterruptible(&h->lock);
	int r=bytes>h->quota-h->used?EDQUOT:0;
	if(!r)h->used+=bytes;
	mutex_unlock(&h->lock);
	return r;
}

static int heap_info(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	heap*h=priv;
	(void)read;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"granule");
	ipcbus_write_int(w,PAGE_SIZE);
	ipcbus_write_key(w,"max");
	ipcbus_write_int(w,(uint64_t)PAGE_SIZE*MIN(DMA_HEAP_MAX_PAGES,1U<<(MAX_ORDER-1)));
	ipcbus_write_key(w,"quota");
	ipcbus_write_int(w,h->quota);
	ipcbus_write_key(w,"used");
	mutex_lock_uninterruptible(&h->lock);
	size_t used=h->used;
	mutex_unlock(&h->lock);
	ipcbus_write_int(w,used);
	ipcbus_write_key(w,"contiguous");
	ipcbus_write_bool(w,h->contiguous);
	ipcbus_write_key(w,"cached");
	ipcbus_write_bool(w,true);
	return ipcbus_write_map_end(w);
}

static int heap_allocate(ipcbus_kcall*call,void*priv){
	heap*h=priv;
	ipcbus_view req=ipcbus_kcall_request(call);
	int64_t size,flags=0,fd_flags=O_RDWR,owner_charge=0;
	ipcbus_view flag=ipcbus_view_get(req,"flags");
	ipcbus_view fd_flag=ipcbus_view_get(req,"fd_flags");
	ipcbus_view owner=ipcbus_view_get(req,"owner_charge");
	size_t count=ipcbus_view_count(req);
	if(ipcbus_kcall_nfiles(call)||ipcbus_view_type(req)!=IPCBUS_TYPE_MAP||
		!ipcbus_view_int(ipcbus_view_get(req,"size"),&size)||size<=0||
		count!=1+(size_t)!!ipcbus_view_size(flag)+(size_t)!!ipcbus_view_size(fd_flag)+
			(size_t)!!ipcbus_view_size(owner)||
		(ipcbus_view_size(flag)&&!ipcbus_view_int(flag,&flags))||flags)return -EINVAL;
	if(ipcbus_view_size(fd_flag)&&!ipcbus_view_int(fd_flag,&fd_flags))return -EINVAL;
	if(ipcbus_view_size(owner)&&!ipcbus_view_int(owner,&owner_charge))return -EINVAL;
	if(owner_charge)return -EACCES;
	if(fd_flags&~(O_CLOEXEC|O_ACCMODE)||
		(fd_flags&O_ACCMODE)==O_ACCMODE)return -EINVAL;
	if((uint64_t)size>SIZE_MAX)return -EOVERFLOW;
	size_t max_bytes=(size_t)PAGE_SIZE*MIN(DMA_HEAP_MAX_PAGES,1U<<(MAX_ORDER-1));
	if((uint64_t)size>max_bytes)return -ENOMEM;
	size_t bytes=round_up((size_t)size,PAGE_SIZE);
	if(h->contiguous){
		unsigned order=0;
		while((size_t)(1U<<order)*PAGE_SIZE<bytes)order++;
		bytes=(size_t)(1U<<order)*PAGE_SIZE;
		if(bytes>max_bytes)return -ENOMEM;
	}
	if(bytes<(size_t)size||heap_reserve(h,bytes))return -EDQUOT;
	file_flag access=(fd_flags&O_ACCMODE)==O_RDONLY?FILE_READ:
		(fd_flags&O_ACCMODE)==O_WRONLY?FILE_WRITE:FILE_READ|FILE_WRITE;
	file*fo;
	int r=dma_heap_alloc_accounted(size,h->contiguous,NULL,access,h,
		heap_release,&fo);
	if(r){heap_release(h,bytes);return -r;}
	ipcbus_writer w;
	const void*data;
	size_t len;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_fd(&w,0);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r){
		ipcbus_kcall_set_reply_fd_flags(call,fd_flags);
		r=ipcbus_kcall_reply_stage(call,data,len,&fo,1);
		if(!r)ipcbus_kcall_reply_commit(call);
	}
	ipcbus_writer_fini(&w);
	file_unref(fo);
	return -r;
}

static int heap_prepare(void){
	int r=0;
	mutex_lock_uninterruptible(&prepare_lock);
	for(unsigned i=0;!r&&i<ARRAY_SIZE(heaps);i++){
		heap*h=&heaps[i];
#ifdef CONFIG_SELFTEST
		if(!h->info&&dma_heap_test_create_hook)dma_heap_test_create_hook(i);
#endif
		/* What a failed attempt left unpublished, the next creates. */
		if(!h->info)r=ipcbus_kproperty_create_lazy(h->path,"Info",IPCBUS_PROP_READONLY,
			0444,NULL,heap_info,h,&h->info);
		if(!r&&!h->allocate)r=ipcbus_kmethod_create_group(h->path,"Allocate",
			0,0,0666,heap_allocate,h,&h->allocate);
	}
	mutex_unlock(&prepare_lock);
	return r;
}

#ifdef CONFIG_SELFTEST
/* Selftests: the lock of the first heap, and the heaps unpublished again for the next prepare. */
mutex*dma_heap_test_lock(void){
	return &heaps[0].lock;
}

void dma_heap_test_unpublish(void){
	mutex_lock_uninterruptible(&prepare_lock);
	for(unsigned i=0;i<ARRAY_SIZE(heaps);i++){
		ipcbus_kproperty_destroy(heaps[i].info);
		heaps[i].info=NULL;
		ipcbus_kmethod_destroy(heaps[i].allocate);
		heaps[i].allocate=NULL;
	}
	mutex_unlock(&prepare_lock);
}
#endif
REGISTER_IPCBUS_NAMESPACE(dma_heap,"/kernel/memory/heaps",heap_prepare);
