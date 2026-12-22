// SPDX-License-Identifier: LGPL-3.0-or-later

#include<kernel/storage/block-registry.h>
#include<kernel/core/kernel.h>
#include<stdio.h>

static gendisk root,part;
static unsigned waits;
static gendisk*target;
static bool took_lock;

int log_trace_errno(int err,const char*file,int line,const char*func){
	(void)file;
	(void)line;
	(void)func;
	return err;
}

void might_sleep(void){}

void spinlock_lock(spinlock*s){
	if(s->val)__builtin_trap();
	s->val=1;
}

void spinlock_unlock(spinlock*s){
	if(!s->val)__builtin_trap();
	s->val=0;
}

uintn_t spinlock_lock_irqsave(spinlock*s){
	spinlock_lock(s);
	return 0;
}

void spinlock_unlock_irqrestore(spinlock*s,uintn_t flags){
	(void)flags;
	spinlock_unlock(s);
}

void blk_disk_retry_release_locked(gendisk*d){
	(void)d;
}

int wait_queue_wait_guarded(wait_queue*q,spinlock*guard){
	if(q!=&root.raw_io_lock.wait||guard!=&root.raw_io_lock.lock||!guard->val||
	   root.in_flight!=1||part.in_flight!=(target==&part))__builtin_trap();
	waits++;
	return EINTR;
}

int wait_queue_wait_guarded_uninterruptible(wait_queue*q,spinlock*guard){
	(void)q;
	(void)guard;
	__builtin_trap();
}

int wait_queue_wake_one(wait_queue*q){
	(void)q;
	__builtin_trap();
}

void warning(const char*fmt,...){
	(void)fmt;
	__builtin_trap();
}

bool blk_disk_read_only(gendisk*d){
	(void)d;
	__builtin_trap();
}

bool blk_disk_media_present(gendisk*d){
	(void)d;
	__builtin_trap();
}

static int interrupted_begin(gendisk*d){
	char token;
	target=d;
	waits=0;
	int r=blk_raw_write_begin_owner(d,&token,&token,&took_lock);
	printf("%s: result=%d expected=%d waits=%u root_io=%u part_io=%u held=%d owner=%d\n",
		d==&root?"disk":"partition",r,EINTR,waits,root.in_flight,part.in_flight,
		root.raw_io_lock.held,root.raw_owner!=NULL);
	return r!=EINTR||took_lock||waits!=1||root.in_flight||part.in_flight||
		!root.raw_io_lock.held||root.raw_io_lock.lock.val||root.raw_owner||
		root.claim_holder||root.claim_count||root.raw_claim_token||
		root.transaction_owner||root.transaction_raw_token||root.transaction_raw_writers;
}

int main(void){
	root.registered=part.registered=true;
	part.parent=&root;
	root.raw_io_lock.held=true;
	int failed=interrupted_begin(&root);
	failed+=interrupted_begin(&part);
	return failed?1:0;
}
