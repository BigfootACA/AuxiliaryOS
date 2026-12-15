/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_STORAGE_BLOCK_BLOCK_TEST_HOOK_H
#define KERNEL_DRIVERS_STORAGE_BLOCK_BLOCK_TEST_HOOK_H

#include<kernel/task/rwsem.h>
#include<kernel/storage/block.h>

#ifdef CONFIG_FULL_SELFTEST
typedef void(*blk_test_hook_fn)(gendisk*disk,void*private);

typedef struct blk_test_hook{
	struct rw_semaphore lock;
	blk_test_hook_fn hook;
	void*private;
	bool active;
}blk_test_hook;

static inline void blk_test_hook_init(blk_test_hook*h){
	init_rwsem(&h->lock);
	h->hook=NULL;
	h->private=NULL;
	h->active=false;
}

static inline void blk_test_hook_set(blk_test_hook*h,blk_test_hook_fn hook,
	void*private){
	if(down_write(&h->lock))return;
	h->hook=hook;
	h->private=private;
	__atomic_store_n(&h->active,hook!=NULL,__ATOMIC_RELEASE);
	up_write(&h->lock);
}

static inline void blk_test_hook_call(blk_test_hook*h,gendisk*disk){
	blk_test_hook_fn hook;
	void*private;
	if(!__atomic_load_n(&h->active,__ATOMIC_ACQUIRE))return;
	if(down_read(&h->lock))return;
	hook=h->hook;
	private=h->private;
	if(hook)hook(disk,private);
	up_read(&h->lock);
}
#endif

#endif
