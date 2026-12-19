/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/mm/page.h>
#include<kernel/dma/fence.h>
#include<kernel/mm/vma.h>
#include<kernel/security/security.h>
#include<kernel/task/cgroup.h>
#include<kernel/task/fd.h>
#include"buffer-private.h"

static void free_storage(dma_buf*b){
	if(b->contiguous&&b->pages[0]){
		for(unsigned i=1;i<b->npages;i++)cgroup_memory_uncharge_page(b->pages[i]);
		free_pages(b->pages[0],b->order);
	}else for(unsigned i=0;i<b->npages;i++)free_page(b->pages[i]);
	free(b->sg);
	if(b->storage){
		dma_buffer_put(b->storage);
	}
	free(b);
}

static int buffer_close(file*fo){
	dma_buf*b=fo->private;
	dma_fence_put(b->last_writer);
	if(b->charge_release)b->charge_release(b->charge_context,b->charge_bytes);
	free_storage(b);
	return 0;
}

static int buffer_size(file*fo,size_t*out){
	dma_buf*b=fo->private;
	*out=b->size;
	return 0;
}

static int buffer_map(file*fo,uintptr_t*addr,off_t off,size_t len,file_flag flag){
	dma_buf*b=fo->private;
	(void)flag;
	if(off<0||(uint64_t)off>=b->size||off%PAGE_SIZE||len>PAGE_SIZE)return EINVAL;
	*addr=(uintptr_t)page_to_virt(b->pages[off/PAGE_SIZE]);
	return 0;
}

static int buffer_check_map_access_locked(file*fo,mm_struct*mm,uint32_t prot){
	dma_buf*b=fo->private;
	if(!(prot&VM_WRITE))return 0;
	bool quarantined=__atomic_load_n(&b->quarantined,__ATOMIC_ACQUIRE);
	const void*owner=__atomic_load_n(&b->cpu_owner,__ATOMIC_ACQUIRE);
	struct mm_struct*write_mm=__atomic_load_n(&b->write_mm,__ATOMIC_ACQUIRE);
	int r=quarantined?EIO:owner&&write_mm==mm?0:EACCES;
	return r;
}

static int buffer_check_map_access(file*fo,mm_struct*mm,uint32_t prot){
	return buffer_check_map_access_locked(fo,mm,prot);
}

static int buffer_map_user(file*fo,mm_struct*mm,uintn_t addr,off_t off,size_t len,
	uint32_t prot,uint32_t flags){
	dma_buf*b=fo->private;
	if(!(flags&VM_SHARED)||!len||off<0||off%PAGE_SIZE||
		(uint64_t)off>=b->size||len>b->size-(size_t)off)return EINVAL;
	if(prot&VM_EXEC)return EACCES;
	if((prot&VM_WRITE)&&!(fo->flags&FILE_WRITE))return EACCES;
	mutex_lock_uninterruptible(&b->lock);
	int r=buffer_check_map_access_locked(fo,mm,prot);
	if(!r)r=mm_map_area(mm,addr,len,prot,flags|VM_NOEXEC,fo,off);
	mutex_unlock(&b->lock);
	return r;
}

static const file_operations buffer_ops={
	.close=buffer_close,.get_size=buffer_size,.map=buffer_map,
	.map_user=buffer_map_user,.map_external=true,
	.check_map_access=buffer_check_map_access,
};

int dma_heap_alloc_accounted(size_t size,bool contiguous,cgroup*owner,
	file_flag access,void*charge_context,
	dma_buf_charge_release_fn charge_release,file**out){
	if(!out||!size)return EINVAL;
	if(size>SIZE_MAX-(PAGE_SIZE-1))return EOVERFLOW;
	size=round_up(size,PAGE_SIZE);
	if(size/PAGE_SIZE>MIN(DMA_HEAP_MAX_PAGES,1U<<(MAX_ORDER-1)))return E2BIG;
	unsigned count=size/PAGE_SIZE;
	dma_buf*b=zalloc(sizeof(*b));
	file*fo=file_new();
	if(!b||!fo){free(b);file_unref(fo);return ENOMEM;}
	b->storage=zalloc(sizeof(*b->storage));
	if(!b->storage){free(b);file_unref(fo);return ENOMEM;}
	b->size=size;
	b->contiguous=contiguous;
	if(contiguous)while((1U<<b->order)<count)b->order++;
	b->npages=contiguous?1U<<b->order:count;
	b->pages=zalloc(b->npages*sizeof(*b->pages));
	b->sg=malloc((contiguous?1:count)*sizeof(*b->sg));
	if(!b->pages||!b->sg){
		free(b->pages);free(b->sg);free(b->storage);free(b);file_unref(fo);
		return ENOMEM;
	}
	b->storage->pages=b->pages;
	b->storage->npages=b->npages;
	b->storage->size=size;
	b->storage->refs=1;
	if(contiguous){
		page*head=alloc_pages(b->order);
		if(!head)goto nomem;
		for(unsigned i=0;i<b->npages;i++)b->pages[i]=pfn_to_page(page_to_pfn(head)+i);
	}
	for(unsigned i=0;i<b->npages;i++){
		page*p=b->pages[i];
		if(!contiguous)p=b->pages[i]=alloc_page();
		if(!p)goto nomem;
		int r=owner?cgroup_memory_charge_page_to(p,CGROUP_MEMORY_FILE,owner):
			cgroup_memory_charge_page(p,CGROUP_MEMORY_FILE);
		if(r){free_storage(b);file_unref(fo);return r;}
		memset(page_to_virt(p),0,PAGE_SIZE);
		if(!contiguous)b->sg[i]=(dma_sg){
			.addr=page_to_phys(p),.len=PAGE_SIZE,
		};
	}
	b->nsg=contiguous?1:count;
	if(contiguous)b->sg[0]=(dma_sg){
		.addr=page_to_phys(b->pages[0]),.len=size,
	};
	mutex_init(&b->lock,"dma-buf");
	b->fo=fo;
	fo->ops=&buffer_ops;
	fo->private=b;
	fo->type=FILE_NORMAL;
	fo->mode=S_IRUSR|S_IWUSR;
	fo->flags=access;
	b->charge_context=charge_context;
	b->charge_release=charge_release;
	b->charge_bytes=contiguous?(size_t)(1U<<b->order)*PAGE_SIZE:size;
	strlcpy(fo->name,"dmabuf",sizeof(fo->name));
	*out=fo;
	return 0;
nomem:
	free_storage(b);
	file_unref(fo);
	return ENOMEM;
}

int dma_heap_alloc_access(size_t size,bool contiguous,cgroup*owner,
	file_flag access,file**out){
	return dma_heap_alloc_accounted(size,contiguous,owner,access,NULL,NULL,out);
}

int dma_heap_alloc(size_t size,bool contiguous,cgroup*owner,file**out){
	return dma_heap_alloc_access(size,contiguous,owner,FILE_READ|FILE_WRITE,out);
}

int dma_buf_get_file(file*fo,bool write,dma_buf**out){
	if(!fo)return EBADF;
	if(!out||fo->ops!=&buffer_ops)return EINVAL;
	if((write&&!(fo->flags&FILE_WRITE))||(!write&&!(fo->flags&FILE_READ)))return EACCES;
	int r=security_file_receive(fo);
	if(r)return r;
	*out=file_ref(fo)->private;
	return 0;
}

int dma_buf_get(int fd,bool write,dma_buf**out){
	file*fo=fd_get(fd);
	int r=dma_buf_get_file(fo,write,out);
	file_unref(fo);
	return r;
}

void dma_buf_put(dma_buf*b){if(b)file_unref(b->fo);}
size_t dma_buf_size(const dma_buf*b){return b->size;}

int dma_buf_attach(dma_buf*b,const dma_buf_import_ops*ops,void*device,
	dma_direction dir,dma_buf_attachment**out){
	if(!b||!out||!ops||!ops->map||!ops->unmap||!ops->get||!ops->put||
		!!ops->sync_cpu!=!!ops->sync_device||(unsigned)dir>DMA_BIDIRECTIONAL)return EINVAL;
	dma_buf_attachment*a=zalloc(sizeof(*a));
	if(!a)return ENOMEM;
	ops->get(device);
	mutex_lock_uninterruptible(&b->lock);
	int r=b->quarantined?EIO:b->cpu_owner?EBUSY:
		ops->map(device,b->sg,b->nsg,dir,&a->mapping);
	if(!r){
		*a=(dma_buf_attachment){.buf=b,.ops=*ops,.device=device,.mapping=a->mapping,
			.dir=dir,.refs=1,.next=b->attachments};
		b->attachments=a;
		file_ref(b->fo);
		*out=a;
	}
	mutex_unlock(&b->lock);
	if(r){ops->put(device);free(a);}
	return r;
}

static bool detach_locked(dma_buf_attachment*a){
	dma_buf*b=a->buf;
	if(--a->refs)return false;
	dma_buf_attachment**link=&b->attachments;
	while(*link!=a)link=&(*link)->next;
	*link=a->next;
	return true;
}

static void attachment_free(dma_buf_attachment*a){
	a->ops.unmap(a->device,a->mapping,a->dir);
	a->ops.put(a->device);
	dma_buf_put(a->buf);
	free(a);
}

void dma_buf_detach(dma_buf_attachment*a){
	if(!a)return;
	dma_buf*b=a->buf;
	mutex_lock_uninterruptible(&b->lock);
	bool removed=detach_locked(a);
	mutex_unlock(&b->lock);
	if(removed)attachment_free(a);
}

dma_buf_attachment*dma_buf_attachment_get(dma_buf_attachment*a){
	mutex_lock_uninterruptible(&a->buf->lock);
	a->refs++;
	mutex_unlock(&a->buf->lock);
	return a;
}

bool dma_buf_attachment_busy(dma_buf_attachment*a){
	mutex_lock_uninterruptible(&a->buf->lock);
	bool busy=a->refs>1;
	mutex_unlock(&a->buf->lock);
	return busy;
}

static bool buffer_matches(const file*fo,const void*data){return fo==data;}

int dma_buf_begin_cpu_mm(dma_buf*b,const void*owner,dma_direction dir,mm_struct*mm){
	if(!b||!owner||(unsigned)dir>DMA_BIDIRECTIONAL)return EINVAL;
	mutex_lock_uninterruptible(&b->lock);
	int r=b->quarantined?EIO:b->cpu_owner||b->accesses?EBUSY:0;
	if(!r){
		for(dma_buf_attachment*a=b->attachments;a;a=a->next){
			a->refs++;
			if(a->ops.sync_cpu)a->ops.sync_cpu(a->device,a->mapping,dir);
		}
		__atomic_store_n(&b->cpu_owner,owner,__ATOMIC_RELEASE);
		b->cpu_dir=dir;
		file_ref(b->fo);
		if(dir!=DMA_FROM_DEVICE)__atomic_store_n(&b->write_mm,mm,__ATOMIC_RELEASE);
		if(dir!=DMA_FROM_DEVICE)mm_invalidate_file_mappings(buffer_matches,b->fo);
	}
	mutex_unlock(&b->lock);
	return r;
}

int dma_buf_begin_cpu(dma_buf*b,const void*owner,dma_direction dir){
	return dma_buf_begin_cpu_mm(b,owner,dir,NULL);
}

static int end_cpu(dma_buf*b,const void*owner,dma_direction dir,bool dead){
	if(!b||!owner)return EINVAL;
	dma_buf_attachment*removed=NULL;
	bool invalidate=false;
	mutex_lock_uninterruptible(&b->lock);
	int r=b->cpu_owner!=owner?EACCES:!dead&&dir!=b->cpu_dir?EINVAL:0;
	if(!r){
		invalidate=__atomic_exchange_n(&b->write_mm,NULL,__ATOMIC_ACQ_REL)!=NULL;
		for(dma_buf_attachment*a=b->attachments,*next;a;a=next){
			next=a->next;
			if(a->ops.sync_device)a->ops.sync_device(a->device,a->mapping,b->cpu_dir);
			if(detach_locked(a)){a->next=removed;removed=a;}
		}
		__atomic_store_n(&b->cpu_owner,NULL,__ATOMIC_RELEASE);
	}
	mutex_unlock(&b->lock);
	if(invalidate)mm_invalidate_file_mappings(buffer_matches,b->fo);
	while(removed){
		dma_buf_attachment*a=removed;
		removed=a->next;
		attachment_free(a);
	}
	if(!r)dma_buf_put(b);
	return r;
}

int dma_buf_end_cpu(dma_buf*b,const void*owner,dma_direction dir){
	return end_cpu(b,owner,dir,false);
}

void dma_buf_cpu_owner_dead(dma_buf*b,const void*owner){
	(void)end_cpu(b,owner,DMA_BIDIRECTIONAL,true);
}
