/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_CORE_RCULIST_H
#define _KERNEL_CORE_RCULIST_H
#include<defines.h>
#include<stdbool.h>
#include<kernel/core/rcupdate.h>

struct list_head{
	struct list_head*next;
	struct list_head*prev;
};
#define LIST_HEAD_INIT(name) {&(name),&(name)}
#define LIST_HEAD(name) struct list_head name=LIST_HEAD_INIT(name)
#define list_entry(ptr,type,member) container_of(ptr,type,member)
#define list_for_each_rcu(pos,head) \
	for((pos)=rcu_dereference((head)->next);(pos)!=(head);(pos)=rcu_dereference((pos)->next))
#define list_for_each_entry_rcu(pos,head,member) \
	for((pos)=list_entry(rcu_dereference((head)->next),__typeof__(*(pos)),member); \
		&(pos)->member!=(head); \
		(pos)=list_entry(rcu_dereference((pos)->member.next),__typeof__(*(pos)),member))

static inline void INIT_LIST_HEAD(struct list_head*head){
	head->next=head;
	head->prev=head;
}

static inline bool list_empty(const struct list_head*head){
	return rcu_access_pointer(head->next)==head;
}

static inline void __list_add_rcu(struct list_head*node,struct list_head*prev,struct list_head*next){
	node->next=next;
	node->prev=prev;
	next->prev=node;
	rcu_assign_pointer(prev->next,node);
}

static inline void list_add_rcu(struct list_head*node,struct list_head*head){
	__list_add_rcu(node,head,head->next);
}

static inline void list_add_tail_rcu(struct list_head*node,struct list_head*head){
	__list_add_rcu(node,head->prev,head);
}

static inline void list_del_rcu(struct list_head*node){
	node->next->prev=node->prev;
	rcu_assign_pointer(node->prev->next,node->next);
}

static inline void list_replace_rcu(struct list_head*old,struct list_head*node){
	node->next=old->next;
	node->prev=old->prev;
	node->next->prev=node;
	rcu_assign_pointer(node->prev->next,node);
}
#endif
