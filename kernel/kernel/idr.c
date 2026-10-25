/* SPDX-License-Identifier: GPL-2.0-only */
#include<errno.h>
#include<limits.h>
#include<kernel/core/idr.h>

struct idr_entry{
	struct idr_entry*next;
	unsigned id;
	void*ptr;
};

void idr_init(struct idr*idr){
	*idr=(struct idr)IDR_INIT(*idr);
}

static int idr_insert(struct idr*idr,struct idr_entry*entry,unsigned start,unsigned end){
	struct idr_entry**p=&idr->head;
	unsigned id=start;
	while(*p&&(*p)->id<id)p=&(*p)->next;
	while(*p&&(*p)->id==id){
		id++;
		p=&(*p)->next;
	}
	if(id>=end)return -ENOSPC;
	entry->id=id;
	entry->next=*p;
	*p=entry;
	return (int)id;
}

static int idr_allocate(struct idr*idr,void*ptr,int start,int end,gfp_t flags,bool cyclic){
	struct idr_entry*entry;
	unsigned limit=end>0?(unsigned)end:(unsigned)INT_MAX+1U;
	unsigned first;
	int r;
	if(start<0)return -EINVAL;
	if((unsigned)start>=limit)return -ENOSPC;
	if(!(entry=kmalloc(sizeof(*entry),flags)))return -ENOMEM;
	entry->ptr=ptr;
	uintn_t irq=spinlock_lock_irqsave(&idr->lock);
	first=start;
	if(cyclic&&idr->idr_next>=first&&idr->idr_next<limit)first=idr->idr_next;
	r=idr_insert(idr,entry,first,limit);
	if(r==-ENOSPC&&first!=(unsigned)start)r=idr_insert(idr,entry,start,first);
	if(r>=0&&cyclic)idr->idr_next=(unsigned)r+1;
	spinlock_unlock_irqrestore(&idr->lock,irq);
	if(r<0)free(entry);
	return r;
}

int idr_alloc(struct idr*idr,void*ptr,int start,int end,gfp_t flags){
	return idr_allocate(idr,ptr,start,end,flags,false);
}

int idr_alloc_cyclic(struct idr*idr,void*ptr,int start,int end,gfp_t flags){
	return idr_allocate(idr,ptr,start,end,flags,true);
}

void*idr_find(struct idr*idr,unsigned long id){
	void*ptr=NULL;
	uintn_t irq=spinlock_lock_irqsave(&idr->lock);
	for(struct idr_entry*p=idr->head;p&&p->id<=id;p=p->next)
		if(p->id==id){ptr=p->ptr;break;}
	spinlock_unlock_irqrestore(&idr->lock,irq);
	return ptr;
}

void*idr_remove(struct idr*idr,unsigned long id){
	struct idr_entry*entry=NULL;
	void*ptr=NULL;
	uintn_t irq=spinlock_lock_irqsave(&idr->lock);
	struct idr_entry**p=&idr->head;
	while(*p&&(*p)->id<id)p=&(*p)->next;
	if(*p&&(*p)->id==id){
		entry=*p;
		*p=entry->next;
		ptr=entry->ptr;
	}
	spinlock_unlock_irqrestore(&idr->lock,irq);
	free(entry);
	return ptr;
}

void*idr_replace(struct idr*idr,void*ptr,unsigned long id){
	void*old=NULL;
	bool found=false;
	uintn_t irq=spinlock_lock_irqsave(&idr->lock);
	for(struct idr_entry*p=idr->head;p&&p->id<=id;p=p->next){
		if(p->id!=id)continue;
		old=p->ptr;
		p->ptr=ptr;
		found=true;
		break;
	}
	spinlock_unlock_irqrestore(&idr->lock,irq);
	errno=found?0:ENOENT;
	return old;
}

void*idr_get_next(struct idr*idr,int*id){
	void*ptr=NULL;
	uintn_t irq=spinlock_lock_irqsave(&idr->lock);
	for(struct idr_entry*p=idr->head;p;p=p->next){
		if(*id<0||p->id<(unsigned)*id||!p->ptr)continue;
		*id=p->id;
		ptr=p->ptr;
		break;
	}
	spinlock_unlock_irqrestore(&idr->lock,irq);
	return ptr;
}

int idr_for_each(struct idr*idr,int(*fn)(int id,void*ptr,void*data),void*data){
	int r=0;
	uintn_t irq=spinlock_lock_irqsave(&idr->lock);
	for(struct idr_entry*p=idr->head;p;p=p->next)
		if(p->ptr&&(r=fn(p->id,p->ptr,data)))break;
	spinlock_unlock_irqrestore(&idr->lock,irq);
	return r;
}

bool idr_is_empty(struct idr*idr){
	uintn_t irq=spinlock_lock_irqsave(&idr->lock);
	bool empty=!idr->head;
	spinlock_unlock_irqrestore(&idr->lock,irq);
	return empty;
}

void idr_destroy(struct idr*idr){
	uintn_t irq=spinlock_lock_irqsave(&idr->lock);
	struct idr_entry*p=idr->head;
	idr->head=NULL;
	idr->idr_next=0;
	spinlock_unlock_irqrestore(&idr->lock,irq);
	while(p){
		struct idr_entry*next=p->next;
		free(p);
		p=next;
	}
}

int ida_alloc_range(struct ida*ida,unsigned min,unsigned max,gfp_t flags){
	if(min>INT_MAX||min>max)return -ENOSPC;
	return idr_alloc(&ida->idr,ida,min,max>=INT_MAX?0:(int)max+1,flags);
}
