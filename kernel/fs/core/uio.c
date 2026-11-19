/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/fs/uio.h>
#include<kernel/mm/vma.h>
#include<kernel/storage/block.h>
#include<kernel/task/task-api.h>
#include<string.h>

static void iter_init(struct iov_iter*i,enum iter_type type,unsigned direction,
	size_t segments,size_t count){
	task*t=task_current();
	*i=(struct iov_iter){.iter_type=type,.data_source=direction==ITER_SOURCE,
		.nr_segs=segments,.count=count,.mm=t?t->mm:NULL};
}

void iov_iter_ubuf(struct iov_iter*i,unsigned direction,void*buffer,size_t count){
	iter_init(i,ITER_UBUF,direction,1,count);
	i->ubuf=buffer;
}

void iov_iter_init(struct iov_iter*i,unsigned direction,const struct iovec*vec,
	size_t segments,size_t count){
	iter_init(i,ITER_IOVEC,direction,segments,count);
	i->iov=vec;
}

void iov_iter_kvec(struct iov_iter*i,unsigned direction,const struct kvec*vec,
	size_t segments,size_t count){
	iter_init(i,ITER_KVEC,direction,segments,count);
	i->kvec=vec;
}

void iov_iter_bvec(struct iov_iter*i,unsigned direction,const bio_vec*vec,
	size_t segments,size_t count){
	iter_init(i,ITER_BVEC,direction,segments,count);
	i->bvec=vec;
}

static void next_segment(struct iov_iter*i){
	if(i->iter_type==ITER_IOVEC)i->iov++;
	else if(i->iter_type==ITER_KVEC)i->kvec++;
	else if(i->iter_type==ITER_BVEC)i->bvec++;
	i->nr_segs--;
	i->iov_offset=0;
}

static size_t iter_segment(struct iov_iter*i,uintn_t*address){
	while(i->count&&i->nr_segs){
		uintn_t base;
		size_t length;
		switch(i->iter_type){
			case ITER_UBUF:
				base=(uintn_t)i->ubuf;length=i->count;
				break;
			case ITER_IOVEC:
				base=(uintn_t)i->iov->iov_base;length=i->iov->iov_len;
				break;
			case ITER_KVEC:
				base=(uintn_t)i->kvec->iov_base;length=i->kvec->iov_len;
				break;
			case ITER_BVEC:
				base=(uintn_t)bio_vec_data(i->bvec);length=i->bvec->len;
				break;
			default:return 0;
		}
		if(i->iter_type!=ITER_UBUF){
			if(i->iov_offset>=length){next_segment(i);continue;}
			length-=i->iov_offset;
		}
		if(i->iov_offset>UINTN_MAX-base)return 0;
		*address=base+i->iov_offset;
		return MIN(i->count,length);
	}
	return 0;
}

void iov_iter_advance(struct iov_iter*i,size_t bytes){
	uintn_t address;
	size_t length;
	bytes=MIN(bytes,i->count);
	while(bytes&&(length=iter_segment(i,&address))){
		size_t n=MIN(bytes,length);
		i->iov_offset+=n;
		i->count-=n;
		bytes-=n;
	}
}

static bool user_iter(const struct iov_iter*i){
	return i->iter_type==ITER_UBUF||i->iter_type==ITER_IOVEC;
}

static size_t iter_copy(void*buffer,size_t bytes,struct iov_iter*i,
	bool to_iter){
	size_t done=0,length;
	uintn_t address;
	if(i->data_source==to_iter)return 0;
	bytes=MIN(bytes,i->count);
	while(done<bytes&&(length=iter_segment(i,&address))){
		size_t n=MIN(bytes-done,length);
		if(user_iter(i))n=MIN(n,PAGE_SIZE-address%PAGE_SIZE);
		if(n>UINTN_MAX-address)break;
		if(user_iter(i)){
			int error=to_iter?mm_copy_to_user(i->mm,address,buffer+done,n):
				mm_copy_from_user(i->mm,buffer+done,address,n);
			if(error)break;
		}else if(to_iter)memcpy((void*)address,buffer+done,n);
		else memcpy(buffer+done,(void*)address,n);
		iov_iter_advance(i,n);
		done+=n;
	}
	return done;
}

size_t copy_to_iter(const void*buffer,size_t bytes,struct iov_iter*i){
	return iter_copy((void*)buffer,bytes,i,true);
}

size_t copy_from_iter(void*buffer,size_t bytes,struct iov_iter*i){
	return iter_copy(buffer,bytes,i,false);
}

static size_t iter_fault(const struct iov_iter*iter,size_t bytes,bool write){
	struct iov_iter i=*iter;
	size_t requested=bytes,done=0,length;
	uintn_t address;
	bytes=MIN(bytes,i.count);
	if(!user_iter(&i))return 0;
	while(done<bytes&&(length=iter_segment(&i,&address))){
		size_t n=MIN(bytes-done,MIN(length,PAGE_SIZE-address%PAGE_SIZE));
		if(n>UINTN_MAX-address||mm_fault_in_user(i.mm,address,write))break;
		iov_iter_advance(&i,n);
		done+=n;
	}
	return requested-done;
}

size_t fault_in_iov_iter_readable(const struct iov_iter*i,size_t bytes){
	return iter_fault(i,bytes,false);
}

size_t fault_in_iov_iter_writeable(const struct iov_iter*i,size_t bytes){
	return iter_fault(i,bytes,true);
}
