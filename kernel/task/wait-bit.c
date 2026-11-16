/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/task/wait-bit.h>
#include<kernel/task/task-api.h>
#include<kernel/core/kernel.h>
#include<errno.h>

#define BIT_WAIT_BUCKETS 64
typedef struct bit_wait_bucket{
	spinlock lock;
	wait_queue wait;
}bit_wait_bucket;

static bit_wait_bucket buckets[BIT_WAIT_BUCKETS]={
	[0 ... BIT_WAIT_BUCKETS-1]={.wait=wait_queue_initiator("bit-wait")},
};

static bit_wait_bucket*bit_bucket(const unsigned long*word,unsigned bit){
	uintn_t key=(uintn_t)word/sizeof(*word);
	key^=key>>6;
	return &buckets[(key+bit)%BIT_WAIT_BUCKETS];
}

wait_queue*bit_waitqueue(const unsigned long*word,unsigned bit){
	if(!word||bit>=sizeof(*word)*8)return NULL;
	return &bit_bucket(word,bit)->wait;
}

int wait_on_bit(unsigned long*word,unsigned bit){
	int r=0;
	if(!word||bit>=sizeof(*word)*8)return EINVAL;
	might_sleep();
	bit_wait_bucket*bucket=bit_bucket(word,bit);
	uintn_t flags=spinlock_lock_irqsave(&bucket->lock);
	while(__atomic_load_n(word,__ATOMIC_ACQUIRE)&(1UL<<bit)){
		r=wait_queue_wait_guarded_irqsave_uninterruptible(
			&bucket->wait,&bucket->lock,&flags);
		if(r)break;
	}
	spinlock_unlock_irqrestore(&bucket->lock,flags);
	return r;
}

void wake_up_bit(unsigned long*word,unsigned bit){
	if(!word||bit>=sizeof(*word)*8)return;
	bit_wait_bucket*bucket=bit_bucket(word,bit);
	uintn_t flags=spinlock_lock_irqsave(&bucket->lock);
	wait_queue_wake_all(&bucket->wait);
	spinlock_unlock_irqrestore(&bucket->lock,flags);
}
