/*
 *
 * Copyright (C) 2021 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Bidirectional linked list from simple-init
 *
 */

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<stddef.h>
#include<stdbool.h>
#include<list.h>

list_ext*list_new(void*data){
	errno=ENOMEM;
	size_t s=sizeof(list_ext)+sizeof(void*);
	list_ext*list=zalloc(s);
	if(unlikely(!list))return NULL;
	list->data=data;
	errno=0;
	return list;
}

int list_add(list*point,list*new){
	errno=0;
	if(unlikely(!point||!new))ERET(EINVAL);
	if(unlikely(point==new))ERET(ELOOP);
	if(!point->next)point->next=new,new->prev=point;
	else{
		list*f,*l;
		if(unlikely(!(f=list_first(new))))return -errno;
		if(unlikely(!(l=list_last(new))))return -errno;
		point->next->prev=l;
		l->next=point->next;
		point->next=f;
		f->prev=point;
	}
	return (errno=0);
}

int list_add_new(list_ext*point,void*data){
	list_ext*new=list_new(data);
	if(unlikely(!new))return -errno;
	int r=list_add(&point->head,&new->head);
	if(unlikely(r<0))free(new);
	return r;
}

int list_insert(list*point,list*new){
	errno=0;
	list*f,*l;
	if(unlikely(!point||!new))ERET(EINVAL);
	if(unlikely(!(l=list_last(new))))return -errno;
	if(!point->prev)point->prev=l,l->next=point;
	else{
		if(unlikely(!(f=list_first(new))))return -errno;
		point->prev->next=l;
		l->prev=point->prev;
		point->prev=f;
		f->next=point;
	}
	ERET(0);
}

int list_insert_new(list_ext*point,void*data){
	list_ext*new=list_new(data);
	if(unlikely(!new))return -errno;
	int r=list_insert(&point->head,&new->head);
	if(unlikely(r<0))free(new);
	return r;
}

int list_push(list*point,list*new){
	return list_add(list_last(point),new);
}

int list_push_new(list_ext*point,void*data){
	return list_add_new(list_last_ext(point),data);
}

int list_unshift(list*point,list*new){
	return list_insert(list_first(point),new);
}

int list_unshift_new(list_ext*point,void*data){
	return list_insert_new(list_first_ext(point),data);
}

int list_count(list*point){
	int t=1;
	errno=0;
	if(unlikely(!point))ERET(EINVAL);
	list*cur=list_first(point);
	if(unlikely(!cur))return -errno;
	while((cur=cur->next)&&cur!=point)t++;
	return t;
}

static int list_swap_neighbor(list*p1,list*p2){
	errno=0;
	if(unlikely(!p1||!p2))ERET(EINVAL);
	if(p1->prev)p1->prev->next=p2;
	if(p2->next)p2->next->prev=p1;
	p1->next=p2->next,p2->prev=p1->prev;
	p1->prev=p2,p2->next=p1;
	return 0;
}

int list_swap_prev(list*point){
	errno=0;
	if(unlikely(!point))ERET(EINVAL);
	if(unlikely(!point->prev))ERET(ENOENT);
	return list_swap_neighbor(point->prev,point);
}

int list_swap_next(list*point){
	errno=0;
	if(unlikely(!point))ERET(EINVAL);
	if(unlikely(!point->next))ERET(ENOENT);
	return list_swap_neighbor(point,point->next);
}

list*list_last(list*point){
	errno=0;
	if(!point)return NULL;
	list*cur=point->next;
	if(!cur)return point;
	while(cur){
		if(unlikely(cur==point))EPRET(ELOOP);
		if(cur->next)cur=cur->next;
		else break;
	}
	return cur;
}

list_ext*list_duplicate(list_ext*lst,list_ext*end){
	list_ext*x,*r;
	if(unlikely(!lst))EPRET(EINVAL);
	if(unlikely(!(x=list_first_ext(lst))))return NULL;
	if(unlikely(!(r=list_new(x->data))))return NULL;
	while((x=list_next_ext(x))&&x!=end){
		if(likely(list_push_new(r,x->data)==0))continue;
		list_free_all((list*)r,NULL);
		return NULL;
	}
	return (list_ext*)r;
}

list_ext*list_duplicate_chars(list_ext*lst,list_ext*end){
	list_ext*x,*r;
	if(unlikely(!lst))EPRET(EINVAL);
	if(unlikely(!(x=list_first_ext((list*)lst))))return NULL;
	if(unlikely(!(r=list_new_strdup(x->data))))return NULL;
	while((x=list_next_ext(x))&&x!=end){
		if(likely(list_push_new_strdup(r,x->data)==0))continue;
		list_free_all((list*)r,NULL);
		return NULL;
	}
	return r;
}

list*list_first(list*point){
	errno=0;
	if(!point)return NULL;
	list*cur=point->prev;
	if(!cur)return point;
	while(cur){
		if(unlikely(cur==point))EPRET(ELOOP);
		if(cur->prev)cur=cur->prev;
		else break;
	}
	return cur;
}

list*list_merge(list*lst1,list*lst2){
	if(unlikely(!lst1||!lst2))EPRET(EINVAL);
	list*l1=list_last(lst1),*l2=list_first(lst2);
	if(unlikely(!l1||!l2))return NULL;
	if(unlikely(list_add(l1,l2)!=0))return NULL;
	return lst1;
}

int list_remove(list*point){
	errno=0;
	if(unlikely(!point))ERET(EINVAL);
	if(point->next&&point->prev){
		point->prev->next=point->next;
		point->next->prev=point->prev;
	}else if(point->next&&!point->prev)point->next->prev=NULL;
	else if(!point->next&&point->prev)point->prev->next=NULL;
	else ERET(ENOENT);
	point->prev=NULL;
	point->next=NULL;
	return 0;
}

int list_default_free(void*data){
	if(likely(data))free(data);
	return 0;
}

int list_free_item(list*point,runnable_t*datafree){
	errno=0;
	if(unlikely(!point))ERET(EINVAL);
	if(point->prev)point->prev->next=NULL;
	if(point->next)point->next->prev=NULL;
	if(datafree){
		list_ext*ext=(list_ext*)point;
		if(ext->data)datafree(ext->data);
		ext->data=NULL;
	}
	free(point);
	return 0;
}

int list_free_all(list*point,runnable_t*datafree){
	errno=0;
	if(unlikely(!point))ERET(EINVAL);
	list*cur=list_first(point),*next;
	if(!cur)cur=point;
	do{
		next=list_next(cur);
		list_free_item(cur,datafree);
	}while((cur=next));
	return 0;
}

int list_free_all_reverse(list*point,runnable_t*datafree){
	errno=0;
	if(unlikely(!point))ERET(EINVAL);
	list*cur=list_last(point),*prev;
	if(!cur)cur=point;
	do{
		prev=list_prev(cur);
		list_free_item(cur,datafree);
	}while((cur=prev));
	return 0;
}

int list_remove_free(list*point,runnable_t*datafree){
	if(unlikely(list_remove((list*)point)<0))return -errno;
	return list_free_item(point,datafree);
}

bool list_is_alone(list*point){
	return point&&!point->prev&&!point->next;
}

int list_obj_add(list**lst,list*item){
	list*l;
	if(unlikely(!item||!lst))ERET(EINVAL);
	if(!*lst)*lst=item;
	else if(unlikely(list_push(*lst,item)!=0))return -errno;
	if((l=list_first(*lst)))*lst=l;
	return 0;
}

int list_obj_insert(list**lst,list*item){
	list*l;
	if(unlikely(!item||!lst))ERET(EINVAL);
	if(!*lst)*lst=item;
	else if(unlikely(list_unshift(*lst,item)!=0))return -errno;
	if((l=list_first(*lst)))*lst=l;
	return 0;
}

int list_obj_add_new(list_ext**lst,void*data){
	if(unlikely(!lst))ERET(EINVAL);
	list_ext*item=list_new(data);
	if(unlikely(!item))return -errno;
	int r=list_obj_add((list**)lst,(list*)item);
	if(unlikely(r<0))list_free_item((list*)item,NULL);
	return r;
}

int list_obj_insert_new(list_ext**lst,void*data){
	if(unlikely(!lst))ERET(EINVAL);
	list_ext*item=list_new(data);
	if(unlikely(!item))return -errno;
	int r=list_obj_insert((list**)lst,(list*)item);
	if(unlikely(r<0))list_free_item((list*)item,NULL);
	return r;
}

int list_obj_replace(list**lst,list*old,list*new){
	if(unlikely(!lst||!old||!new))ERET(EINVAL);
	list_remove(new);
	if(*lst==old)*lst=new;
	new->prev=old->prev,new->next=old->next;
	if(old->prev)old->prev->next=new;
	if(old->next)old->next->prev=new;
	return 0;
}

int list_obj_strip(list**lst,list*item){
	if(unlikely(!item||!lst))ERET(EINVAL);
	if(list_is_alone(*lst)){
		if(unlikely(*lst!=item))ERET(ENOENT);
		*lst=NULL;
		errno = 0;
		return 0;
	}else if(*lst==item){
		if(item->prev)*lst=item->prev;
		if(item->next)*lst=item->next;
	}
	return list_remove(item);
}

int list_obj_del(list**lst,list*item,runnable_t*datafree){
	if(unlikely(!item||!lst))ERET(EINVAL);
	if(unlikely(list_obj_strip(lst,item)!=0))return -errno;
	list_free_item(item,datafree);
	return 0;
}

list_ext*list_lookup_data(list_ext*lst,void*data){
	if(unlikely(!lst||!data))EPRET(EINVAL);
	list_ext*cur=list_first_ext(lst);
	if(cur)while(cur->data!=data&&(cur=list_next_ext(cur)));
	if(!cur||cur->data!=data)EPRET(ENOENT);
	return cur;
}

int list_obj_del_data(list_ext**lst,void*data,runnable_t*datafree){
	if(unlikely(!lst))ERET(EINVAL);
	list_ext*item=list_lookup_data(*lst,data);
	if(unlikely(!item))return -errno;
	return list_obj_del((list**)lst,(list*)item,datafree);
}

int list_sort(list*lst,list_sorter sorter){
	int r=0;
	list*f;
	bool changed=false;
	if(unlikely(!lst||!sorter))ERET(EINVAL);
	do{
		changed=false;
		if(!(f=list_first(lst)))continue;
		do{
			if(!f->next)continue;
			if(!sorter(f,f->next))continue;
			list_swap_neighbor(f,f->next);
			changed=true,r++;
		}while((f=f->next));
	}while(changed);
	return r;
}

list*list_search_one(list*lst,list_comparator comparator,void*data){
	list*f;
	if(!lst)return NULL;
	if(unlikely(!comparator))EPRET(EINVAL);
	if((f=list_first(lst)))do{
		if(comparator(f,data))return f;
	}while((f=f->next));
	return NULL;
}

bool list_pointer_comparator(list*f,void*v){
	return LIST_DATA(f,void*)==v;
}

bool list_string_comparator(list*f,void*v){
	LIST_DATA_DECLARE(str,f,char*);
	return likely(str&&v)&&strcmp(str,(char*)v)==0;
}

bool list_string_case_comparator(list*f,void*v){
	LIST_DATA_DECLARE(str,f,char*);
	return likely(str&&v)&&strcasecmp(str,(char*)v)==0;
}

bool list_string_sorter(list*l1,list*l2){
	LIST_DATA_DECLARE(s1,l1,char*);
	LIST_DATA_DECLARE(s2,l2,char*);
	if(unlikely(!s1||!s2))return false;
	for(size_t i=0;s1[i]&&s2[i];i++)
		if(s1[i]!=s2[i])return s1[i]>s2[i];
	return false;
}

list*list_search_string(list*lst,const char*str){
	return list_search_one(lst,list_string_comparator,(void*)str);
}

list*list_search_case_string(list*lst,const char*str){
	return list_search_one(lst,list_string_case_comparator,(void*)str);
}

int list_reverse(list*lst){
	list*l,*n;
	if((l=list_first(lst)))do{
		n=l->prev;
		l->prev=l->next;
		l->next=n;
	}while((l=l->prev));
	return 0;
}

char*list_string_append(list_ext*lst,char*buff,size_t len,char*sep){
	list_ext*l;
	if((l=list_first_ext(lst)))do{
		LIST_DATA_DECLARE(str,l,char*);
		if(unlikely(!str))continue;
		if(sep)strlcat(buff,sep,len);
		strlcat(buff,str,len);
	}while((l=list_next_ext(l)));
	return buff;
}

/*
 * The FIFO queue.
 *
 * Same nodes, same links, one extra pointer kept by the queue itself. That
 * pointer is the difference between an append that walks the whole list and
 * one that does not.
 */

void list_queue_push(list_queue*q,list*item){
	if(unlikely(!q||!item))return;
	item->next=NULL;
	item->prev=q->tail;
	if(q->tail)q->tail->next=item;
	else q->head=item;
	q->tail=item;
	q->count++;
}

void list_queue_push_head(list_queue*q,list*item){
	if(unlikely(!q||!item))return;
	item->prev=NULL;
	item->next=q->head;
	if(q->head)q->head->prev=item;
	else q->tail=item;
	q->head=item;
	q->count++;
}

void list_queue_insert_before(list_queue*q,list*at,list*item){
	if(unlikely(!q||!item))return;
	if(!at){
		list_queue_push(q,item);
		return;
	}
	item->next=at;
	item->prev=at->prev;
	if(at->prev)at->prev->next=item;
	else q->head=item;
	at->prev=item;
	q->count++;
}

list*list_queue_pop(list_queue*q){
	list*item;
	if(unlikely(!q)||!(item=q->head))return NULL;
	if((q->head=item->next))q->head->prev=NULL;
	else q->tail=NULL;
	item->prev=item->next=NULL;
	if(likely(q->count>0))q->count--;
	return item;
}

void list_queue_remove(list_queue*q,list*item){
	if(unlikely(!q||!item))return;
	if(item->prev)item->prev->next=item->next;
	else if(q->head==item)q->head=item->next;
	if(item->next)item->next->prev=item->prev;
	else if(q->tail==item)q->tail=item->prev;
	item->prev=item->next=NULL;
	if(likely(q->count>0))q->count--;
}

bool list_queue_empty(const list_queue*q){
	return !q||!q->head;
}
