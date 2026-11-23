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

static unsigned read_batch(struct address_space*m,folio**batch,unsigned nr){
	if(nr==1)return !read_folio(m,batch[0]);
	optical_node*node=container_of(m,optical_node,mapping);
	uint64_t pos=batch[0]->index<<PAGE_SIZE_BITS;
	size_t bytes=MIN(m->size-pos,(uint64_t)nr*PAGE_SIZE),done=0;
#ifdef CONFIG_FULL_SELFTEST
	if(node->test_fail_batch)return 0;
#endif
	/* The synchronous block interface takes a linear buffer. */
	uint8_t*buffer=mm_slab_alloc_flags(bytes,0);
	if(!buffer)return 0;
	int r=optical_node_read(node,pos,buffer,bytes,&done);
	unsigned count=0;
	if(r!=ESTALE&&r!=ENOMEDIUM)while(count<nr){
		size_t off=count*PAGE_SIZE,part=MIN(bytes-off,(size_t)PAGE_SIZE);
		if(off+part>done)break;
		memcpy(page_to_virt(batch[count]),buffer+off,part);
		count++;
	}
	mm_slab_free(buffer);
	return count;
}

const struct address_space_operations optical_aops={
	.read_folio=read_folio,.readahead=read_batch,
};

/* Build a private list of immutable pins, then publish the entire prefix at
 * one media generation. No I/O or cache lock nests inside the media lock. */
struct read_pins{
	struct read_pins*next;
	unsigned nr;
	folio*pages[32];
};

static int prepare_read(file*fo,uint64_t offset,size_t wanted,struct read_pins*tail,size_t*ready){
	optical_node*node=fo->userdata;
	while(*ready<wanted){
		if(tail->nr==ARRAYLEN(tail->pages)){
			tail->next=zalloc(sizeof(*tail));
			if(!tail->next)return ENOMEM;
			tail=tail->next;
		}
		uint64_t pos=offset+*ready;
		size_t inside=pos&(PAGE_SIZE-1),bytes=0;
		folio*f;
		int r=filemap_read_folio(fo->f_mapping,&fo->f_ra,pos,wanted-*ready,&f,&bytes);
		if(r==EIO||r==ENOMEM){
			/* A failed full-page fill need not cover the requested bytes. */
			f=alloc_pages_flags(0,0);
			if(!f)return ENOMEM;
			r=optical_node_read(node,pos,(uint8_t*)page_to_virt(f)+inside,
				MIN(wanted-*ready,PAGE_SIZE-inside),&bytes);
			if(!bytes){
				folio_put(f);
				return r?:EIO;
			}
		}else if(r||!f)return r;
		tail->pages[tail->nr++]=f;
		*ready+=bytes;
		if(r)return r;
	}
	return 0;
}

static void copy_pins(struct read_pins*p,size_t inside,uint8_t*dst,size_t len){
	for(;p;p=p->next)for(unsigned i=0;i<p->nr;i++){
		size_t n=MIN(len,PAGE_SIZE-inside);
		memcpy(dst,(uint8_t*)page_to_virt(p->pages[i])+inside,n);
		dst+=n;
		len-=n;
		inside=0;
	}
}

static void put_pins(struct read_pins*head){
	for(struct read_pins*p=head,*next;p;p=next){
		next=p->next;
		for(unsigned i=0;i<p->nr;i++)folio_put(p->pages[i]);
		if(p!=head)free(p);
	}
}

int optical_cached_read(file*fo,uint64_t offset,void*data,size_t length,size_t*done){
	if(!done)return EINVAL;
	*done=0;
	if(!fo||!fo->userdata||(!data&&length))return EINVAL;
	optical_node*node=fo->userdata;
	int r=optical_check_media(node->super);
	struct read_pins pins={};
	size_t ready=0;
	if(!r&&offset<node->size&&length){
		r=prepare_read(fo,offset,MIN((uint64_t)length,node->size-offset),&pins,&ready);
#ifdef CONFIG_FULL_SELFTEST
		if(node->test_before_accept)node->test_before_accept(node);
#endif
		if(r!=ESTALE&&r!=ENOMEDIUM){
			int err=blk_disk_media_read_lock(node->super->disk,node->super->generation);
			if(err)r=err;
			else{
				if(ready&&(!r||r==EIO||r==ENOMEM)){
					copy_pins(&pins,offset&(PAGE_SIZE-1),data,ready);
					*done=ready;
					r=0;
				}
				blk_disk_media_read_unlock(node->super->disk);
			}
		}
	}
	put_pins(&pins);
	if(r==ESTALE||r==ENOMEDIUM)filemap_invalidate(fo->f_mapping);
	return r;
}
