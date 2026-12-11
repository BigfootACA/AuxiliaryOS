/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<kernel/dma/buffer.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/mm/page.h>

typedef struct heap{
	const char*path;
	bool contiguous;
	ipcbus_kproperty*info;
	ipcbus_kmethod*allocate;
}heap;

static heap heaps[]={
	{.path="/kernel/memory/heaps/system"},
	{.path="/kernel/memory/heaps/contiguous",.contiguous=true},
};

static int heap_info(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	heap*h=priv;
	(void)read;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"granule");
	ipcbus_write_int(w,PAGE_SIZE);
	ipcbus_write_key(w,"max");
	ipcbus_write_int(w,(uint64_t)PAGE_SIZE*MIN(DMA_HEAP_MAX_PAGES,1U<<(MAX_ORDER-1)));
	ipcbus_write_key(w,"contiguous");
	ipcbus_write_bool(w,h->contiguous);
	ipcbus_write_key(w,"cached");
	ipcbus_write_bool(w,true);
	return ipcbus_write_map_end(w);
}

static int heap_allocate(ipcbus_kcall*call,void*priv){
	heap*h=priv;
	ipcbus_view req=ipcbus_kcall_request(call);
	int64_t size,flags=0;
	ipcbus_view flag=ipcbus_view_get(req,"flags");
	size_t count=ipcbus_view_count(req);
	if(ipcbus_kcall_nfiles(call)||ipcbus_view_type(req)!=IPCBUS_TYPE_MAP||
		!ipcbus_view_int(ipcbus_view_get(req,"size"),&size)||size<=0||
		count!=1+(size_t)!!ipcbus_view_size(flag)||
		(ipcbus_view_size(flag)&&!ipcbus_view_int(flag,&flags))||flags)return EINVAL;
	if((uint64_t)size>SIZE_MAX)return EOVERFLOW;
	file*fo;
	int r=dma_heap_alloc(size,h->contiguous,NULL,&fo);
	if(r)return r;
	ipcbus_writer w;
	const void*data;
	size_t len;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_fd(&w,0);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kcall_reply_files(call,data,len,&fo,1);
	ipcbus_writer_fini(&w);
	file_unref(fo);
	return r;
}

static int heap_prepare(void){
	for(unsigned i=0;i<ARRAY_SIZE(heaps);i++){
		heap*h=&heaps[i];
		int r=0;
		if(!h->info)r=ipcbus_kproperty_create_lazy(h->path,"Info",IPCBUS_PROP_READONLY,
			0444,NULL,heap_info,h,&h->info);
		if(!r&&!h->allocate)r=ipcbus_kmethod_create_mode(h->path,"Allocate",
			0,0666,heap_allocate,h,&h->allocate);
		if(r)return r;
	}
	return 0;
}
REGISTER_IPCBUS_NAMESPACE(dma_heap,"/kernel/memory/heaps",heap_prepare);
