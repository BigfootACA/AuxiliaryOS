/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/core/xarray.h>
#include<kernel/mm/page.h>
#include<errno.h>
#include<string.h>

#define XA_SHIFT 6
#define XA_SLOTS (1U<<XA_SHIFT)
#define XA_MASK (XA_SLOTS-1)

struct xa_node{
	struct rcu_head rcu;
	uint64_t base,present,marks[XA_PRESENT];
	unsigned shift;
	void*slots[XA_SLOTS];
};

static unsigned slot(const struct xa_node*n,uint64_t index){
	return (index>>n->shift)&XA_MASK;
}

static uint64_t base(uint64_t index,unsigned shift){
	return index&(~(uint64_t)XA_MASK<<shift);
}

static void free_node(struct rcu_head*rcu){
	mm_slab_free(container_of(rcu,struct xa_node,rcu));
}

static void*load(struct xarray*xa,uint64_t index){
	struct xa_node*n=rcu_dereference(xa->root);
	while(n&&base(index,n->shift)==n->base){
		void*entry=rcu_dereference(n->slots[slot(n,index)]);
		if(!n->shift)return entry;
		n=entry;
	}
	return NULL;
}

void*xa_load_locked(struct xarray*xa,uint64_t index){
	return load(xa,index);
}

void*xa_load(struct xarray*xa,uint64_t index){
	rcu_read_lock();
	void*entry=xa_load_locked(xa,index);
	rcu_read_unlock();
	return entry;
}

/* Internal nodes skip common leading digits; splitting needs at most two nodes. */
static int store(struct xarray*xa,uint64_t index,void*entry,void**old,bool exclusive,uint32_t alloc_flags){
	struct xa_node*spares[2]={};
	unsigned count=0;
	int error=0;
	if(!entry)return EINVAL;
	for(;;){
		uintn_t flags=spinlock_lock_irqsave(&xa->xa_lock);
		struct xa_node*n=xa->root,*parent=NULL;
		unsigned pos=0;
		while(n&&base(index,n->shift)==n->base&&n->shift){
			parent=n;
			pos=slot(n,index);
			n=n->slots[pos];
		}
		if(n&&base(index,n->shift)==n->base){
			unsigned i=slot(n,index);
			if(exclusive&&n->slots[i])error=EEXIST;
			else{
				if(old)*old=n->slots[i];
				n->present|=UINT64_C(1)<<i;
				rcu_assign_pointer(n->slots[i],entry);
			}
		}else if(count<(n?2U:1U)){
			spinlock_unlock_irqrestore(&xa->xa_lock,flags);
			struct xa_node*new=NULL;
#ifdef CONFIG_FULL_SELFTEST
			if(!xa->test_fail_node)
#endif
				new=mm_slab_alloc_flags(sizeof(*new),alloc_flags);
			if(!new){
				error=ENOMEM;
				break;
			}
			memset(new,0,sizeof(*new));
			spares[count++]=new;
			continue;
		}else{
			struct xa_node*leaf=spares[--count],*top=leaf;
			leaf->base=base(index,0);
			unsigned i=slot(leaf,index);
			leaf->slots[i]=entry;
			leaf->present=UINT64_C(1)<<i;
			if(n){
				top=spares[--count];
				unsigned shift=XA_SHIFT;
				while(base(index,shift)!=base(n->base,shift))shift+=XA_SHIFT;
				top->base=base(index,shift);
				top->shift=shift;
				unsigned a=slot(top,n->base),b=slot(top,index);
				top->slots[a]=n;
				top->slots[b]=leaf;
				top->present=(UINT64_C(1)<<a)|(UINT64_C(1)<<b);
				for(unsigned m=0;m<XA_PRESENT;m++)
					if(n->marks[m])top->marks[m]=UINT64_C(1)<<a;
			}
			if(parent){
				parent->present|=UINT64_C(1)<<pos;
				rcu_assign_pointer(parent->slots[pos],top);
			}else rcu_assign_pointer(xa->root,top);
			if(old)*old=NULL;
		}
		spinlock_unlock_irqrestore(&xa->xa_lock,flags);
		break;
	}
	while(count)mm_slab_free(spares[--count]);
	return error;
}

int xa_store(struct xarray*xa,uint64_t index,void*entry,void**old){
	if(entry)return store(xa,index,entry,old,false,0);
	void*erased=xa_erase(xa,index);
	if(old)*old=erased;
	return 0;
}

int xa_insert(struct xarray*xa,uint64_t index,void*entry){
	return xa_insert_flags(xa,index,entry,0);
}

int xa_insert_flags(struct xarray*xa,uint64_t index,void*entry,uint32_t alloc_flags){
	return store(xa,index,entry,NULL,true,alloc_flags);
}

static void write_mark(struct xarray*xa,struct xa_node*n,unsigned m,uint64_t bit,bool set){
#ifdef CONFIG_FULL_SELFTEST
	if(xa->test_mark_writes)*xa->test_mark_writes|=1U<<m;
#else
	(void)xa;
#endif
	if(set)n->marks[m]|=bit;
	else n->marks[m]&=~bit;
}

static void*change(struct xarray*xa,struct xa_node*n,uint64_t index,enum xa_mark mark,bool set){
	if(!n||base(index,n->shift)!=n->base)return NULL;
	unsigned i=slot(n,index);
	uint64_t bit=UINT64_C(1)<<i;
	void*entry=n->slots[i];
	if(!entry)return NULL;
	if(n->shift){
		struct xa_node*child=entry;
		entry=change(xa,child,index,mark,set);
		if(!entry)return NULL;
		if(mark!=XA_PRESENT){
			write_mark(xa,n,mark,bit,child->marks[mark]!=0);
			return entry;
		}
		for(unsigned m=0;m<XA_PRESENT;m++)
			write_mark(xa,n,m,bit,child->marks[m]!=0);
		if(child->present)return entry;
		rcu_assign_pointer(n->slots[i],NULL);
		call_rcu(&child->rcu,free_node);
	}else{
		if(mark!=XA_PRESENT){
			write_mark(xa,n,mark,bit,set);
			return entry;
		}
		rcu_assign_pointer(n->slots[i],NULL);
		for(unsigned m=0;m<XA_PRESENT;m++)n->marks[m]&=~bit;
	}
	n->present&=~bit;
	return entry;
}

void*xa_erase_locked(struct xarray*xa,uint64_t index){
	struct xa_node*n=xa->root;
	void*entry=change(xa,n,index,XA_PRESENT,false);
	if(n&&!n->present){
		rcu_assign_pointer(xa->root,NULL);
		call_rcu(&n->rcu,free_node);
	}
	return entry;
}

void*xa_erase(struct xarray*xa,uint64_t index){
	uintn_t flags=spinlock_lock_irqsave(&xa->xa_lock);
	void*entry=xa_erase_locked(xa,index);
	spinlock_unlock_irqrestore(&xa->xa_lock,flags);
	return entry;
}

void*xa_erase_if(struct xarray*xa,uint64_t index,void*expected){
	uintn_t flags=spinlock_lock_irqsave(&xa->xa_lock);
	struct xa_node*n=xa->root;
	rcu_read_lock();
	void*entry=load(xa,index);
	if(entry==expected){
		(void)change(xa,n,index,XA_PRESENT,false);
		if(n&&!n->present){
			rcu_assign_pointer(xa->root,NULL);
			call_rcu(&n->rcu,free_node);
		}
	}else entry=NULL;
	rcu_read_unlock();
	spinlock_unlock_irqrestore(&xa->xa_lock,flags);
	return entry;
}

static void mark_entry(struct xarray*xa,uint64_t index,enum xa_mark mark,bool set){
	if((unsigned)mark>=XA_PRESENT)return;
	uintn_t flags=spinlock_lock_irqsave(&xa->xa_lock);
	change(xa,xa->root,index,mark,set);
	spinlock_unlock_irqrestore(&xa->xa_lock,flags);
}

void xa_set_mark(struct xarray*xa,uint64_t index,enum xa_mark mark){
	mark_entry(xa,index,mark,true);
}

void xa_clear_mark(struct xarray*xa,uint64_t index,enum xa_mark mark){
	mark_entry(xa,index,mark,false);
}

static void*find(struct xa_node*n,uint64_t*index,uint64_t max,enum xa_mark filter){
	if(!n||n->base>max||base(*index,n->shift)>n->base)return NULL;
	uint64_t bits=filter==XA_PRESENT?n->present:n->marks[filter];
	if(*index>n->base)bits&=~UINT64_C(0)<<slot(n,*index);
	while(bits){
		unsigned i=__builtin_ctzll(bits);
		uint64_t start=n->base|((uint64_t)i<<n->shift);
		if(start>max)break;
		if(!n->shift){
			*index=start;
			return n->slots[i];
		}
		void*entry=find(n->slots[i],index,max,filter);
		if(entry)return entry;
		bits&=bits-1;
	}
	return NULL;
}

void*xa_find_locked(struct xarray*xa,uint64_t*index,uint64_t max,enum xa_mark filter){
	if(!index||*index>max||(unsigned)filter>XA_PRESENT)return NULL;
	return find(xa->root,index,max,filter);
}

void*xa_find(struct xarray*xa,uint64_t*index,uint64_t max,enum xa_mark filter){
	uintn_t flags=spinlock_lock_irqsave(&xa->xa_lock);
	void*entry=xa_find_locked(xa,index,max,filter);
	spinlock_unlock_irqrestore(&xa->xa_lock,flags);
	return entry;
}

bool xa_get_mark(struct xarray*xa,uint64_t index,enum xa_mark mark){
	return (unsigned)mark<XA_PRESENT&&xa_find(xa,&index,index,mark)!=NULL;
}
