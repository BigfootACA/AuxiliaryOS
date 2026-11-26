// SPDX-License-Identifier: LGPL-3.0-or-later

#include<kernel/storage/block-registry.h>
#include<kernel/core/kernel.h>
#include<stdio.h>

static gendisk root,part;
static unsigned enter_root,enter_part,exit_root,exit_part,mode;
static unsigned claims,releases;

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
	if(q!=&root.raw_io_lock.wait&&q!=&root.transaction_wait)__builtin_trap();
	return 0;
}

int wait_queue_wait_guarded_uninterruptible(wait_queue*q,spinlock*guard){
	(void)q;
	(void)guard;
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
	if(d==&root){
		enter_root++;
		if(mode==1)return ENODEV;
	}
	if(d==&part){
		enter_part++;
		if(mode==2)return EOVERFLOW;
	}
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
	claims++;
	return 0;
}

void blk_release_range(gendisk*d,void*holder,sector_t start,sector_t count){
	(void)d;
	(void)holder;
	(void)start;
	(void)count;
	releases++;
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
		root.in_flight=mode==2;
		part.in_flight=mode==2?2:0;
		int r=blk_transaction_begin(&part,&token,0,1);
		printf("mode=%u result=%d root_enter=%u part_enter=%u root_exit=%u part_exit=%u\n",
			mode,r,enter_root,enter_part,exit_root,exit_part);
		if(r==0||root.in_flight!=(mode==2)||part.in_flight!=(mode==2?2:0)||
			took_lock||exit_root!=(mode==2)||exit_part)return 1;
		enter_root=enter_part=exit_root=exit_part=0;
	}
	printf("rollback done\n");
	root.in_flight=part.in_flight=mode=0;
	root.registered=part.registered=true;part.parent=&root;root.capacity=2;part.capacity=1;
	root.lifetime_lock.val=part.lifetime_lock.val=root.claim_lock.val=0;part.claim_lock.val=0;
	mutex_init(&root.raw_io_lock,"block-raw-io");
	{
		char owner;
		bool took_lock=false;
		if(blk_transaction_begin(&part,&owner,0,1))return 1;
		if(blk_raw_write_begin_owner(&part,&owner,&owner,&took_lock)||took_lock)return 1;
		if(blk_transaction_end(&part,&owner)!=EBUSY)return 1;
		printf("end active writers=%u owner=%d claim=%u\n",
			root.transaction_raw_writers,root.transaction_owner!=NULL,root.claim_count);
		blk_raw_write_end_owner(&part,&owner,&owner,took_lock);
		if(blk_transaction_end_wait(&part,&owner))return 1;
		if(blk_transaction_end_wait(&part,&owner))return 1;
		printf("end result=0 held=%d owner=%d writers=%u claims=%u releases=%u\n",
			root.raw_io_lock.held,root.transaction_owner!=NULL,
			root.transaction_raw_writers,claims,releases);
		if(root.raw_io_lock.held||root.transaction_owner||root.transaction_raw_writers||
			root.raw_owner||root.claim_holder||claims!=releases)return 1;
	}
	return 0;
}
