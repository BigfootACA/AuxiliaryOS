/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"optical.h"
#include<kernel/mm/filemap.h>

static int read_folio(struct address_space*m,folio*f){
	optical_node*node=container_of(m,optical_node,mapping);
	uint64_t pos=f->index<<PAGE_SIZE_BITS;
	size_t done=0,bytes=MIN(m->size-pos,(uint64_t)PAGE_SIZE);
	int r=optical_node_read(node,pos,page_to_virt(f),bytes,&done);
	return r?r:done==bytes?0:EIO;
}

static int read_batch(struct address_space*m,folio**batch,unsigned nr){
	if(nr==1)return read_folio(m,batch[0]);
	optical_node*node=container_of(m,optical_node,mapping);
	uint64_t pos=batch[0]->index<<PAGE_SIZE_BITS;
	size_t bytes=MIN(m->size-pos,(uint64_t)nr*PAGE_SIZE),done=0;
	/* The synchronous block interface takes a linear buffer. */
	uint8_t*buffer=mm_slab_alloc_flags(bytes,0);
	if(!buffer)return ENOMEM;
	int r=optical_node_read(node,pos,buffer,bytes,&done);
	if(!r&&done!=bytes)r=EIO;
	if(!r)for(unsigned i=0;i<nr;i++){
		size_t off=i*PAGE_SIZE;
		memcpy(page_to_virt(batch[i]),buffer+off,MIN(bytes-off,(size_t)PAGE_SIZE));
	}
	mm_slab_free(buffer);
	return r;
}

const struct address_space_operations optical_aops={
	.read_folio=read_folio,.readahead=read_batch,
};

int optical_cached_read(file*fo,uint64_t offset,void*data,size_t length,size_t*done){
	if(!fo||!fo->userdata||!done||(!data&&length))return EINVAL;
	optical_node*node=fo->userdata;
	*done=0;
	int r=optical_check_media(node->super);
	if(r||offset>=node->size||!length)return r;
	struct kvec v={data,length};
	struct iov_iter iter;
	iov_iter_kvec(&iter,ITER_DEST,&v,1,length);
	r=filemap_read(fo->f_mapping,&fo->f_ra,offset,&iter,done);
	/* A bad sector elsewhere in a folio must not hide a readable prefix. */
	size_t wanted=MIN((uint64_t)length,node->size-offset);
	if(*done<wanted&&(!r||r==EIO||r==ENOMEM)){
		size_t direct=0;
		r=optical_node_read(node,offset+*done,(uint8_t*)data+*done,wanted-*done,&direct);
		*done+=direct;
	}
	return r?r:optical_check_media(node->super);
}
