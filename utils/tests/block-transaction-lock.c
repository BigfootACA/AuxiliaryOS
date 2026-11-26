// SPDX-License-Identifier: LGPL-3.0-or-later

#include<kernel/storage/block-registry.h>
#include<kernel/core/kernel.h>
#include<stdio.h>

static gendisk root,part;
static unsigned enter_root,enter_part,exit_root,exit_part,mode;

int log_trace_errno(int err,const char*file,int line,const char*func){
	(void)file;
	(void)line;
	(void)func;
	return err;
}

void spinlock_lock(spinlock*s){
	if(s->val)__builtin_trap();
	s->val=1;
}

void spinlock_init(spinlock*s){
	s->val=0;
}

void spinlock_unlock(spinlock*s){
	if(!s->val)__builtin_trap();
	s->val=0;
}

int wait_queue_wait_guarded(wait_queue*q,spinlock*guard){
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
	return false;
}

bool blk_disk_media_present(gendisk*d){
	(void)d;
	return true;
}

int blk_disk_enter_io(gendisk*d){
	if(d==&root&&++enter_root==mode)return ENODEV;
	if(d==&part&&++enter_part==mode)return EOVERFLOW;
	return 0;
}

void blk_disk_exit_io(gendisk*d){
	if(d==&root)exit_root++;
	if(d==&part)exit_part++;
}

int blk_claim_range(gendisk*d,void*holder,sector_t start,sector_t count){
	(void)d;
	(void)holder;
	(void)start;
	(void)count;
	return 0;
}

void blk_release_range(gendisk*d,void*holder,sector_t start,sector_t count){
	(void)d;
	(void)holder;
	(void)start;
	(void)count;
}

int main(void){
	root.registered=part.registered=true;
	part.parent=&root;
	root.capacity=2;
	part.capacity=1;
	root.lifetime_lock.val=part.lifetime_lock.val=root.claim_lock.val=0;
	part.claim_lock.val=root.claim_lock.val=0;
	mutex_init(&root.raw_io_lock,"block-raw-io");
	for(mode=1;mode<=2;mode++){
		char token;
		bool took_lock=false;
		root.in_flight=part.in_flight=mode==2;
		int r=blk_transaction_begin(&part,&token,0,1);
		printf("mode=%u result=%d root_enter=%u part_enter=%u root_exit=%u part_exit=%u\n",
			mode,r,enter_root,enter_part,exit_root,exit_part);
		if(r==0||root.in_flight!=1||part.in_flight!=2||took_lock)return 1;
		enter_root=enter_part=exit_root=exit_part=0;
	}
	return 0;
}
