/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * IPCBUS shared memory windows
 *
 * An SHM value names part of a memfd sealed against shrinking, with
 * F_SEAL_SHRINK, read only or writable; one that is not is EPERM. A file
 * exported by a driver as shared backing is accepted too, for memory such
 * as a device BAR that cannot be a memfd. The receiver is not handed the
 * backing file itself but a window onto it: a file that maps only the pages
 * around that part and only with the rights the sender asked for, and could
 * give. A read only window cannot be mapped writable, and so cannot be made
 * writable with mprotect later either.
 *
 * A window of a window refers to the memfd directly, so forwarding one
 * from process to process never builds a chain.
 */
#define TAG "ipcbus"
#include"ipcbus-private.h"
#include<kernel/mm/shmem.h>

typedef struct shm_window{
	file*backing;
	// page aligned, in backing
	uint64_t base;
	uint64_t size;
}shm_window;

unsigned ipcbus_alive_windows;

static int window_close(file*fo){
	shm_window*w=fo->private;
	fo->private=NULL;
	if(!w)return 0;
	file_unref(w->backing);
	free(w);
	__atomic_sub_fetch(&ipcbus_alive_windows,1,__ATOMIC_RELAXED);
	return 0;
}

/*
 * How much of the window there is: its pages, but no further than the
 * memfd goes, whose last page may be partly past its end. Sealed against
 * shrinking, it never ends before the range the window was made for.
 */
static uint64_t window_extent(const shm_window*w){
	size_t object;
	if(file_get_size(w->backing,&object)||object<=w->base)return 0;
	return MIN(w->size,(uint64_t)object-w->base);
}

static int window_map_common(
	file*fo,uintptr_t*addr,off_t off,size_t len,file_flag flag,page**held
){
	shm_window*w=fo->private;
	uint64_t extent;
	if(!w||off<0)return EINVAL;
	extent=window_extent(w);
	if((uint64_t)off>=extent||len>w->size-(uint64_t)off)return EINVAL;
	// a fault asks for a whole page, of which the memfd's last has only so much
	len=(size_t)MIN((uint64_t)len,extent-(uint64_t)off);
	if(held)return file_map_ref(
		w->backing,addr,(off_t)(w->base+(uint64_t)off),len,flag,held
	);
	return file_map(w->backing,addr,(off_t)(w->base+(uint64_t)off),len,flag);
}

static int window_map(file*fo,uintptr_t*addr,off_t off,size_t len,file_flag flag){
	return window_map_common(fo,addr,off,len,flag,NULL);
}

static int window_map_ref(
	file*fo,uintptr_t*addr,off_t off,size_t len,file_flag flag,page**held
){
	if(unlikely(!held))RET(EINVAL);
	*held=NULL;
	return window_map_common(fo,addr,off,len,flag,held);
}

// a window's mappings are its object's, cut short with it
static file*window_mapped_from(file*fo){
	shm_window*w=fo->private;
	return w?w->backing:NULL;
}

static int window_get_size(file*fo,size_t*size){
	shm_window*w=fo->private;
	if(!w||!size)return EINVAL;
	*size=(size_t)window_extent(w);
	return 0;
}

const file_operations ipcbus_shm_ops={
	.close=window_close,
	.map=window_map,
	.map_ref=window_map_ref,
	.get_size=window_get_size,
	.mapped_from=window_mapped_from,
};

/*
 * Where [offset, offset+size) of fo, a memfd or a window, lies in its
 * memfd, *backing, which takes no reference, and from *start, with the
 * rights asked for checked.
 */
int ipcbus_shm_resolve(file*fo,uint64_t offset,uint64_t size,bool writable,file**backing,uint64_t*start){
	int error=security_ipcbus_shm_map(fo,offset,size,writable);
	if(error)return error;
	shm_window*src=NULL;
	uint64_t limit;
	size_t object;
	*backing=NULL;
	if(fo->ops==&ipcbus_shm_ops){
		src=fo->private;
		*backing=src->backing;
		limit=window_extent(src);
	}else if(shmem_file_is(fo)){
		unsigned seals;
		/*
		 * Sealed against shrinking, or the sender could cut the pages away
		 * under the receiver as it reads them: a window of one is checked
		 * once, its object sealed for good.
		 */
		if(shmem_get_seals(fo,&seals)||!(seals&SHMEM_SEAL_SHRINK))return EPERM;
		if(file_get_size(fo,&object))return EBADF;
		*backing=fo;
		limit=object;
	}else if(fo->ops&&fo->ops->shm_backing){
		if(!fo->ops->map||!fo->ops->get_size)return EBADF;
		if(file_get_size(fo,&object))return EBADF;
		*backing=fo;
		limit=object;
	}else return EBADF;
	if(!size||offset>limit||size>limit-offset)return EINVAL;
	// no more rights than the sender's own handle has
	if(writable&&!has_bit(fo->flags,FILE_WRITE))return EACCES;
	*start=(src?src->base:0)+offset;
	return 0;
}

/*
 * A window on [offset, offset+size) of fo, a memfd or a window, with
 * *inner set to where that range starts in the new window.
 */
int ipcbus_shm_window(file*fo,uint64_t offset,uint64_t size,bool writable,file**out,uint64_t*inner){
	uint64_t start,base,end;
	file*backing,*wf;
	shm_window*w;
	int r;
	*out=NULL;
	if((r=ipcbus_shm_resolve(fo,offset,size,writable,&backing,&start)))return r;
	base=round_down(start,(uint64_t)PAGE_SIZE);
	end=round_up(start+size,(uint64_t)PAGE_SIZE);
	if(!(w=zalloc(sizeof(*w))))return ENOMEM;
	if(!(wf=file_new())){
		free(w);
		return ENOMEM;
	}
	__atomic_add_fetch(&ipcbus_alive_windows,1,__ATOMIC_RELAXED);
	w->backing=file_ref(backing);
	w->base=base;
	w->size=end-base;
	wf->ops=&ipcbus_shm_ops;
	wf->private=w;
	wf->type=FILE_NORMAL;
	wf->mode=S_IRUSR|(writable?S_IWUSR:0);
	wf->flags=FILE_READ|(writable?FILE_WRITE:0);
	strlcpy(wf->name,"anon_inode:[ipcbus-shm]",sizeof(wf->name));
	*inner=start-base;
	*out=wf;
	return 0;
}
