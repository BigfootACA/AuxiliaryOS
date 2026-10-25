/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_CORE_SKBUFF_H
#define _KERNEL_CORE_SKBUFF_H
#include<assert.h>
#include<string.h>
#include<kernel/core/gfp.h>
#include<kernel/core/kref.h>
#include<kernel/core/spinlock.h>

struct skb_shared_data;
struct sk_buff{
	struct sk_buff*next;
	struct sk_buff*prev;
	unsigned char*head;
	unsigned char*data;
	unsigned char*tail;
	unsigned char*end;
	unsigned len;
	unsigned priority;
	uint16_t protocol;
	unsigned char cb[48] __attribute__((aligned(8)));
	struct kref users;
	struct skb_shared_data*shared;
};

struct sk_buff_head{
	struct sk_buff*next;
	struct sk_buff*prev;
	unsigned qlen;
	spinlock lock;
};

extern struct sk_buff*alloc_skb(unsigned size,gfp_t flags);
extern struct sk_buff*skb_clone(struct sk_buff*skb,gfp_t flags);
extern struct sk_buff*skb_copy(const struct sk_buff*skb,gfp_t flags);
extern void kfree_skb(struct sk_buff*skb);
extern bool skb_cloned(const struct sk_buff*skb);
extern void skb_queue_head_init(struct sk_buff_head*head);
extern void __skb_queue_head(struct sk_buff_head*head,struct sk_buff*skb);
extern void __skb_queue_tail(struct sk_buff_head*head,struct sk_buff*skb);
extern void __skb_unlink(struct sk_buff*skb,struct sk_buff_head*head);
extern struct sk_buff*__skb_dequeue(struct sk_buff_head*head);
extern struct sk_buff*__skb_dequeue_tail(struct sk_buff_head*head);
extern void skb_queue_head(struct sk_buff_head*head,struct sk_buff*skb);
extern void skb_queue_tail(struct sk_buff_head*head,struct sk_buff*skb);
extern void skb_unlink(struct sk_buff*skb,struct sk_buff_head*head);
extern struct sk_buff*skb_dequeue(struct sk_buff_head*head);
extern struct sk_buff*skb_dequeue_tail(struct sk_buff_head*head);
extern void skb_queue_purge(struct sk_buff_head*head);

static inline struct sk_buff*skb_get(struct sk_buff*skb){
	kref_get(&skb->users);
	return skb;
}

static inline bool skb_shared(const struct sk_buff*skb){return kref_read(&skb->users)!=1;}
static inline unsigned skb_headroom(const struct sk_buff*skb){return skb->data-skb->head;}
static inline unsigned skb_tailroom(const struct sk_buff*skb){return skb->end-skb->tail;}
static inline unsigned char*skb_tail_pointer(const struct sk_buff*skb){return skb->tail;}
static inline unsigned char*skb_end_pointer(const struct sk_buff*skb){return skb->end;}
static inline unsigned skb_headlen(const struct sk_buff*skb){return skb->len;}

static inline void skb_reserve(struct sk_buff*skb,unsigned len){
	assert(!skb->len&&len<=skb_tailroom(skb));
	skb->data+=len;
	skb->tail+=len;
}

static inline void*skb_put(struct sk_buff*skb,unsigned len){
	unsigned char*p=skb->tail;
	assert(len<=skb_tailroom(skb));
	skb->tail+=len;
	skb->len+=len;
	return p;
}

static inline void*skb_put_data(struct sk_buff*skb,const void*data,unsigned len){
	void*p=skb_put(skb,len);
	memcpy(p,data,len);
	return p;
}

static inline void*skb_put_zero(struct sk_buff*skb,unsigned len){
	void*p=skb_put(skb,len);
	memset(p,0,len);
	return p;
}

static inline void*skb_push(struct sk_buff*skb,unsigned len){
	assert(len<=skb_headroom(skb));
	skb->data-=len;
	skb->len+=len;
	return skb->data;
}

static inline void*skb_pull(struct sk_buff*skb,unsigned len){
	if(len>skb->len)return NULL;
	skb->data+=len;
	skb->len-=len;
	return skb->data;
}

static inline void skb_trim(struct sk_buff*skb,unsigned len){
	if(len>=skb->len)return;
	skb->len=len;
	skb->tail=skb->data+len;
}

static inline bool skb_queue_empty(const struct sk_buff_head*head){return !head->qlen;}
static inline unsigned skb_queue_len(const struct sk_buff_head*head){return head->qlen;}
static inline struct sk_buff*skb_peek(const struct sk_buff_head*head){
	return head->next==(const struct sk_buff*)head?NULL:head->next;
}
static inline struct sk_buff*skb_peek_tail(const struct sk_buff_head*head){
	return head->prev==(const struct sk_buff*)head?NULL:head->prev;
}
#define skb_queue_walk(head,skb) \
	for((skb)=(head)->next;(skb)!=(struct sk_buff*)(head);(skb)=(skb)->next)
#endif
