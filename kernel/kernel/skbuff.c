/* SPDX-License-Identifier: GPL-2.0-only */
#include<limits.h>
#include<kernel/core/skbuff.h>

struct skb_shared_data{
	struct kref refs;
	unsigned char data[] __attribute__((aligned(16)));
};

struct sk_buff*alloc_skb(unsigned size,gfp_t flags){
	struct sk_buff*skb;
	struct skb_shared_data*shared;
	if(size>UINT_MAX-sizeof(*shared))return NULL;
	if(!(skb=kmalloc(sizeof(*skb),flags)))return NULL;
	if(!(shared=kmalloc(sizeof(*shared)+size,flags))){free(skb);return NULL;}
	memset(skb,0,sizeof(*skb));
	kref_init(&skb->users);
	kref_init(&shared->refs);
	skb->shared=shared;
	skb->head=skb->data=skb->tail=shared->data;
	skb->end=skb->head+size;
	return skb;
}

static void skb_data_release(struct kref*ref){
	free(container_of(ref,struct skb_shared_data,refs));
}

static void skb_release(struct kref*ref){
	struct sk_buff*skb=container_of(ref,struct sk_buff,users);
	kref_put(&skb->shared->refs,skb_data_release);
	free(skb);
}

void kfree_skb(struct sk_buff*skb){
	if(skb)kref_put(&skb->users,skb_release);
}

bool skb_cloned(const struct sk_buff*skb){
	return kref_read(&skb->shared->refs)!=1;
}

struct sk_buff*skb_clone(struct sk_buff*skb,gfp_t flags){
	struct sk_buff*clone=kmalloc(sizeof(*clone),flags);
	if(!clone)return NULL;
	*clone=*skb;
	clone->next=clone->prev=NULL;
	kref_init(&clone->users);
	kref_get(&clone->shared->refs);
	return clone;
}

struct sk_buff*skb_copy(const struct sk_buff*skb,gfp_t flags){
	struct sk_buff*copy=alloc_skb(skb->end-skb->head,flags);
	if(!copy)return NULL;
	skb_reserve(copy,skb_headroom(skb));
	skb_put(copy,skb->len);
	memcpy(copy->head,skb->head,skb->tail-skb->head);
	memcpy(copy->cb,skb->cb,sizeof(copy->cb));
	copy->priority=skb->priority;
	copy->protocol=skb->protocol;
	return copy;
}

void skb_queue_head_init(struct sk_buff_head*head){
	head->next=head->prev=(struct sk_buff*)head;
	head->qlen=0;
	spinlock_init(&head->lock);
}

static void skb_insert(struct sk_buff*skb,struct sk_buff*prev,struct sk_buff*next,struct sk_buff_head*head){
	skb->prev=prev;
	skb->next=next;
	if(prev==(struct sk_buff*)head)head->next=skb;
	else prev->next=skb;
	if(next==(struct sk_buff*)head)head->prev=skb;
	else next->prev=skb;
	head->qlen++;
}

void __skb_queue_head(struct sk_buff_head*head,struct sk_buff*skb){
	skb_insert(skb,(struct sk_buff*)head,head->next,head);
}

void __skb_queue_tail(struct sk_buff_head*head,struct sk_buff*skb){
	skb_insert(skb,head->prev,(struct sk_buff*)head,head);
}

void __skb_unlink(struct sk_buff*skb,struct sk_buff_head*head){
	if(skb->prev==(struct sk_buff*)head)head->next=skb->next;
	else skb->prev->next=skb->next;
	if(skb->next==(struct sk_buff*)head)head->prev=skb->prev;
	else skb->next->prev=skb->prev;
	skb->next=skb->prev=NULL;
	head->qlen--;
}

struct sk_buff*__skb_dequeue(struct sk_buff_head*head){
	struct sk_buff*skb=skb_peek(head);
	if(skb)__skb_unlink(skb,head);
	return skb;
}

struct sk_buff*__skb_dequeue_tail(struct sk_buff_head*head){
	struct sk_buff*skb=skb_peek_tail(head);
	if(skb)__skb_unlink(skb,head);
	return skb;
}

void skb_queue_head(struct sk_buff_head*head,struct sk_buff*skb){
	uintn_t flags=spinlock_lock_irqsave(&head->lock);
	__skb_queue_head(head,skb);
	spinlock_unlock_irqrestore(&head->lock,flags);
}

void skb_queue_tail(struct sk_buff_head*head,struct sk_buff*skb){
	uintn_t flags=spinlock_lock_irqsave(&head->lock);
	__skb_queue_tail(head,skb);
	spinlock_unlock_irqrestore(&head->lock,flags);
}

void skb_unlink(struct sk_buff*skb,struct sk_buff_head*head){
	uintn_t flags=spinlock_lock_irqsave(&head->lock);
	__skb_unlink(skb,head);
	spinlock_unlock_irqrestore(&head->lock,flags);
}

struct sk_buff*skb_dequeue(struct sk_buff_head*head){
	uintn_t flags=spinlock_lock_irqsave(&head->lock);
	struct sk_buff*skb=__skb_dequeue(head);
	spinlock_unlock_irqrestore(&head->lock,flags);
	return skb;
}

struct sk_buff*skb_dequeue_tail(struct sk_buff_head*head){
	uintn_t flags=spinlock_lock_irqsave(&head->lock);
	struct sk_buff*skb=__skb_dequeue_tail(head);
	spinlock_unlock_irqrestore(&head->lock,flags);
	return skb;
}

void skb_queue_purge(struct sk_buff_head*head){
	struct sk_buff*skb;
	while((skb=skb_dequeue(head)))kfree_skb(skb);
}
